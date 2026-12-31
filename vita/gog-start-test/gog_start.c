#include "gog_start.h"
#if VITA_GOG_RACE_PLAY
#include "text_entry.h"
#endif
#if VITA_GOG_RACE_PLAY
#include "gpu_timing.h"
#include "render_thread.h"
#include "race_report.h"
#endif
#if VITA_GOG_RACE_PLAY
#include "input_latency.h"
#include "boonta_replay.h"
#include "scene_tick_probe.h"
#include "write_set.h"
#include "race_view_serial.h"
#include "unicorn_ledger.h"
#include "world_renderer.h"
#include "wide_view.h"
#include <psp2/io/fcntl.h>
#include "vita_audio.h"
#include "win32_audio.h"
#include "movie_player.h"
#include "movie_start.h"
#include "course_textures.h"
#include "picture_limit.h"
#endif
#include "guest_pc_profile.h"
#if VITA_GOG_WORLD_CULL
#include "world_cull.h"
#endif
#if VITA_GOG_SPLINE_MATRIX
#include "spline_matrix_live.h"
#endif
#if VITA_GOG_RACE_TICK
#include "race_tick.h"
#if VITA_GOG_FRAME_GAP
#include "frame_gap.h"
#endif
#if VITA_GOG_RACE_PLAY
#include "static_track.h"
#include "menu_quad.h"
#endif
#define map_game_memory race_tick_map
#else
#define map_game_memory uc_mem_map
#endif
#if VITA_GOG_TRACK_CACHE
#include "track_cache.h"
#endif
#if VITA_GOG_MESH_FACE_BATCH
#include "mesh_face_batch.h"
#endif
#if VITA_GOG_COLLISION_LIVE
#include "collision_live.h"
#endif
#if VITA_GOG_MESH_TRANSFORM
#include "mesh_transform.h"
#endif
#if VITA_GOG_FACE_GEOMETRY
#include "face_geometry_live.h"
#endif
#if VITA_GOG_CAMERA_PROJECTION
#include "camera_projection.h"
#endif
#if VITA_GOG_MODEL_COLOR
#include "model_color.h"
#endif
#ifdef VITA_GOG_MATRIX_RECOMP
#include "matrix_recomp.h"
#endif
#if VITA_GOG_CLIP_RACE_REPLAY
#include "clip_race_replay.h"
#endif
#if VITA_GOG_CLIP_LIVE
#include "clip_live.h"
#endif
#if VITA_GOG_RACE_DRIVE
#include "race_drive.h"
#endif
#if VITA_GOG_FACE_PACK
#include "face_pack_live.h"
#endif
#if VITA_GOG_LIGHT_REPLAY
#include "light_replay.h"
#endif
#include "vita_graphics.h"
#include "win32_draw.h"
#include "win32_files.h"
#include "win32_input.h"
#include "win32_nls.h"
#include "win32_registry.h"
#include "win32_version.h"
#include "win32_window.h"

#include <inttypes.h>
#include <malloc.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <unicorn/unicorn.h>
#include <unicorn/vita-profile.h>
#include <unicorn/x86.h>
#include <zlib.h>

// 10.76: statistics-only timings (stat_clock.h) only with the marker timer-stats (race_drive.c).
bool stat_clock_on;

#if VITA_GOG_CLIP_RECOMP
bool run_clip_recomp_test(uc_engine *uc, FILE *log);
#endif

enum {
    FILE_SIZE = 872448, IMAGE_BASE = 0x00400000, IMAGE_SIZE = 0x00ad0000,
    ENTRY = 0x004a0a60, WIN_MAIN = 0x004238d0, PAGE_SIZE = 4096,
    STACK_TOP = 0x20010000, STACK_SIZE = 0x100000, STACK_BASE = STACK_TOP - STACK_SIZE,
    TEB_BASE = 0x30000000, GDT_BASE = TEB_BASE + PAGE_SIZE,
    TEB_THREAD_ID = 0x24, TEB_LAST_ERROR = 0x34, TEB_TLS_SLOTS = 0x0e10, TLS_SLOT_COUNT = 64,
    STARTUP_THREAD_ID = 1, CRT_THREAD_DATA_SIZE = 0x74,
    COMMAND_LINE_BASE = 0x31000000, KERNEL32_HANDLE = 0x70000000,
    IMPORT_BASE = 0x50000000, IMPORT_STRIDE = 16,
    UNIMPLEMENTED_IMPORT_BASE = IMPORT_BASE + PAGE_SIZE, MAX_UNIMPLEMENTED_IMPORTS = 256,
    MAX_PE_IMPORT_NAME = 128,
    CALLBACK_RETURN = IMPORT_BASE + PAGE_SIZE - IMPORT_STRIDE,
    RESERVATION_BASE = 0x60000000, RESERVATION_CAPACITY = 0x00400000,
    WIN32_HEAP_BASE = 0x61000000, WIN32_HEAP_CAPACITY = 32 * 1024 * 1024,
    WIN32_HEAP_COMMIT_STEP = 256 * 1024,
    TCG_CACHE_BYTES = 16 * 1024 * 1024,
    HEAP_ALIGNMENT = 8, HEAP_NO_SERIALIZE = 1, HEAP_ZERO_MEMORY = 8,
    CRT_IO_TABLE = 0x00ecd500, CRT_IO_COUNT = 0x00ecd600,
    CRT_IO_ENTRY_SIZE = 0x24, CRT_IO_ENTRIES = 32, CRT_IO_SIZE = CRT_IO_ENTRY_SIZE * CRT_IO_ENTRIES,
    STARTUPINFOA_SIZE = 68, STD_HANDLE_COUNT = 3, STD_HANDLE_BASE = 0x1000,
    STD_INPUT_HANDLE = -10, STD_OUTPUT_HANDLE = -11, STD_ERROR_HANDLE = -12,
    FILE_TYPE_DISK = 1, FILE_TYPE_CHAR = 2, CRT_OPEN_TEXT_DEVICE = 0xc1,
    CRT_CODEPAGE = 0x00dfae90, CRT_CHAR_FLAGS = 0x00dfac89, CRT_CASE_MAP = 0x00dfad90,
    CRT_ARGC = 0x00dfaa88, CRT_ARGV = 0x00dfaa8c, CRT_ENVP = 0x00dfaa94,
    CRT_MODULE_PATH = 0x00dfab78,
    MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000, PAGE_READWRITE = 4,
};

#define GUEST_PROGRAM_PATH "C:\\Racer\\SWEP1RCR.EXE"
#define GUEST_START_OPTION "-i"
static const char guest_command_line[] = "\"" GUEST_PROGRAM_PATH "\" " GUEST_START_OPTION;

// "-i" leaves out the three films before the main menu. The game passes over an option it does not know, so a start with films gets
// "-m" (10.27) and everything else stays as it was.
static const char *guest_start_option(void)
{
#if VITA_GOG_RACE_PLAY
    if (movie_player_enabled()) return "-m";
#endif
    return GUEST_START_OPTION;
}

static const char guest_module_path[] = GUEST_PROGRAM_PATH;

_Static_assert(sizeof(uc_control_type) == 4, "Unicorn control codes require 32 bits");

static uint16_t read_le16(const uint8_t *data)
{
    return (uint16_t)(data[0] | data[1] << 8);
}

static uint32_t read_le32(const uint8_t *data)
{
    return read_le16(data) | (uint32_t)read_le16(data + 2) << 16;
}

static void write_le32(uint8_t *data, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) {
        data[i] = (uint8_t)(value >> (8 * i));
    }
}

static bool map_gog_pe(const uint8_t *file, uint8_t *image)
{
    // Only called after checking the size and CRC of the reference GOG build.
    uint32_t pe = read_le32(file + 0x3c);
    if (memcmp(file, "MZ", 2) != 0 || pe > FILE_SIZE - 24
        || memcmp(file + pe, "PE\0\0", 4) != 0
        || read_le16(file + pe + 4) != 0x14c) {
        return false;
    }
    unsigned sections = read_le16(file + pe + 6);
    unsigned optional_size = read_le16(file + pe + 20);
    uint32_t optional = pe + 24;
    if (optional_size < 112 || optional_size > FILE_SIZE - optional
        || read_le16(file + optional) != 0x10b
        || read_le32(file + optional + 16) != ENTRY - IMAGE_BASE
        || read_le32(file + optional + 28) != IMAGE_BASE
        || read_le32(file + optional + 56) != IMAGE_SIZE
        || read_le32(file + optional + 72) != STACK_SIZE) {
        return false;
    }
    uint32_t headers = read_le32(file + optional + 60);
    if (headers > FILE_SIZE || sections > (FILE_SIZE - optional - optional_size) / 40) {
        return false;
    }
    memcpy(image, file, headers);
    const uint8_t *section = file + optional + optional_size;
    for (unsigned index = 0; index < sections; ++index, section += 40) {
        uint32_t virtual_size = read_le32(section + 8);
        uint32_t rva = read_le32(section + 12);
        uint32_t raw_size = read_le32(section + 16);
        uint32_t offset = read_le32(section + 20);
        if (rva > IMAGE_SIZE || virtual_size > IMAGE_SIZE - rva || raw_size > IMAGE_SIZE - rva
            || offset > FILE_SIZE || raw_size > FILE_SIZE - offset) {
            return false;
        }
        memcpy(image + rva, file + offset, raw_size);
    }
    return true;
}

static uint8_t *load_gog_pe(FILE *exe, FILE *log)
{
    if (exe == NULL) {
        fputs("error=missing_exe\n", log);
        return NULL;
    }
    uint8_t *file = malloc(FILE_SIZE);
    if (file == NULL) {
        fputs("error=file_allocation\n", log);
        return NULL;
    }
    uint8_t *image = NULL;
    if (fread(file, 1, FILE_SIZE, exe) != FILE_SIZE || fgetc(exe) != EOF || ferror(exe)) {
        fputs("error=unexpected_file_size_or_read_error\n", log);
    } else {
        uint32_t checksum = (uint32_t)crc32(0, file, FILE_SIZE);
        fprintf(log, "file_crc32=%08" PRIx32 "\n", checksum);
        if (checksum != UINT32_C(0xf7eb1244)) {
            fputs("error=unsupported_gog_build\n", log);
        } else {
            // Page aligned: the page copies for CPU2 (frame_image.c) need it. calloc only promises 8 bytes, and a session in which it gave
            // no more crashed at the first race (0.9.0-beta.2, Mon Gazza Speedway).
            image = memalign(PAGE_SIZE, IMAGE_SIZE);
            if (image == NULL) {
                fputs("error=image_allocation\n", log);
                free(file);
                return NULL;
            }
            memset(image, 0, IMAGE_SIZE);
            fprintf(log, "guest_image=%08" PRIxPTR "\n", (uintptr_t)image);
            if (!map_gog_pe(file, image)) {
                fputs("error=invalid_pe_layout\n", log);
                free(image);
                image = NULL;
            }
        }
    }
    free(file);
    return image;
}

typedef struct {
    const char *name;
    uint32_t result;
    unsigned arg_count;
} Win32Import;

enum {
    GET_VERSION, HEAP_CREATE, VIRTUAL_ALLOC, INIT_CRITICAL_SECTION,
    TLS_ALLOC, ENTER_CRITICAL_SECTION, LEAVE_CRITICAL_SECTION,
    TLS_SET_VALUE, GET_CURRENT_THREAD_ID, HEAP_ALLOC, GET_STARTUP_INFO,
    GET_STD_HANDLE, GET_FILE_TYPE, SET_HANDLE_COUNT, GET_ACP,
    GET_CP_INFO, GET_STRING_TYPE, MULTIBYTE_TO_WIDE, MAP_STRING, WIDE_TO_MULTIBYTE,
    HEAP_FREE, GET_COMMAND_LINE, GET_ENVIRONMENT, FREE_ENVIRONMENT,
    GET_MODULE_FILENAME, GET_MODULE_HANDLE, GET_PROC_ADDRESS, IS_PROCESSOR_FEATURE_PRESENT,
    LOAD_ICON, LOAD_CURSOR, GET_STOCK_OBJECT, REGISTER_CLASS, FIND_WINDOW, GET_SYSTEM_METRICS,
    CREATE_WINDOW, SHOW_WINDOW, UPDATE_WINDOW, DEFAULT_WINDOW_PROC, INIT_COMMON_CONTROLS, SET_WINDOW_POS,
    GET_LAST_ERROR, SET_LAST_ERROR, TLS_GET_VALUE, TIME_GET_TIME,
    INTERLOCKED_INCREMENT, INTERLOCKED_DECREMENT,
    CREATE_FILE, CREATE_DIRECTORY, DELETE_FILE, READ_FILE, WRITE_FILE, SET_FILE_POINTER, CLOSE_HANDLE,
    FIND_FIRST_FILE, FIND_NEXT_FILE, FIND_CLOSE, FILE_TIME_LOCAL, FILE_TIME_SYSTEM, GET_TIME_ZONE_INFORMATION,
    REG_CREATE_KEY, REG_OPEN_KEY, REG_QUERY_VALUE, REG_SET_VALUE, REG_CLOSE_KEY,
    DIRECT_DRAW_ENUMERATE, DIRECT_DRAW_CREATE,
    GET_FILE_VERSION_INFO_SIZE, GET_FILE_VERSION_INFO, QUERY_VERSION_VALUE,
    GET_DRIVE_TYPE, GET_VOLUME_INFORMATION, FORMAT_VERSION_QUERY, CREATE_FONT, DELETE_GDI_OBJECT,
    CO_INITIALIZE, CO_UNINITIALIZE, CO_CREATE_INSTANCE, DIRECT_INPUT_CREATE,
    GET_KEY_NAME, GET_COMPUTER_NAME, PEEK_MESSAGE, GET_CURSOR_POS, SET_CURSOR_POS, MAP_VIRTUAL_KEY,
    SMUSH_STARTUP, SMUSH_SET_VOLUME, SMUSH_PLAY, SMUSH_SHUTDOWN,
#if VITA_GOG_RACE_PLAY
    CREATE_EVENT, SET_EVENT, CREATE_THREAD, TERMINATE_THREAD, DELETE_CRITICAL_SECTION, SET_CONSOLE_TEXT_ATTRIBUTE, WRITE_CONSOLE,
#endif
    STARTUP_HEAP_HANDLE = 0x555,
};

static const Win32Import imports[] = {
    [GET_VERSION] = {"GetVersion", 0x00010a04, 0},
    [HEAP_CREATE] = {"HeapCreate", 0, 3},
    [VIRTUAL_ALLOC] = {"VirtualAlloc", 0, 4},
    [INIT_CRITICAL_SECTION] = {"InitializeCriticalSection", 0, 1},
    [TLS_ALLOC] = {"TlsAlloc", 0, 0},
    [ENTER_CRITICAL_SECTION] = {"EnterCriticalSection", 0, 1},
    [LEAVE_CRITICAL_SECTION] = {"LeaveCriticalSection", 0, 1},
    [TLS_SET_VALUE] = {"TlsSetValue", 0, 2},
    [GET_CURRENT_THREAD_ID] = {"GetCurrentThreadId", STARTUP_THREAD_ID, 0},
    [HEAP_ALLOC] = {"HeapAlloc", 0, 3},
    [GET_STARTUP_INFO] = {"GetStartupInfoA", 0, 1},
    [GET_STD_HANDLE] = {"GetStdHandle", 0, 1},
    [GET_FILE_TYPE] = {"GetFileType", 0, 1},
    [SET_HANDLE_COUNT] = {"SetHandleCount", 0, 1},
    [GET_ACP] = {"GetACP", WIN32_ANSI_CODEPAGE, 0},
    [GET_CP_INFO] = {"GetCPInfo", 0, 2},
    [GET_STRING_TYPE] = {"GetStringTypeW", 0, 4},
    [MULTIBYTE_TO_WIDE] = {"MultiByteToWideChar", 0, 6},
    [MAP_STRING] = {"LCMapStringW", 0, 6},
    [WIDE_TO_MULTIBYTE] = {"WideCharToMultiByte", 0, 8},
    [HEAP_FREE] = {"HeapFree", 0, 3},
    [GET_COMMAND_LINE] = {"GetCommandLineA", COMMAND_LINE_BASE, 0},
    [GET_ENVIRONMENT] = {"GetEnvironmentStringsW", 0, 0},
    [FREE_ENVIRONMENT] = {"FreeEnvironmentStringsW", 0, 1},
    [GET_MODULE_FILENAME] = {"GetModuleFileNameA", 0, 3},
    [GET_MODULE_HANDLE] = {"GetModuleHandleA", 0, 1},
    [GET_PROC_ADDRESS] = {"GetProcAddress", 0, 2},
    [IS_PROCESSOR_FEATURE_PRESENT] = {"IsProcessorFeaturePresent", 0, 1},
    [LOAD_ICON] = {"LoadIconA", 0, 2},
    [LOAD_CURSOR] = {"LoadCursorA", 0, 2},
    [GET_STOCK_OBJECT] = {"GetStockObject", 0, 1},
    [REGISTER_CLASS] = {"RegisterClassExA", 0, 1},
    [FIND_WINDOW] = {"FindWindowA", 0, 2},
    [GET_SYSTEM_METRICS] = {"GetSystemMetrics", 0, 1},
    [CREATE_WINDOW] = {"CreateWindowExA", 0, 12},
    [SHOW_WINDOW] = {"ShowWindow", 0, 2},
    [UPDATE_WINDOW] = {"UpdateWindow", 0, 1},
    [DEFAULT_WINDOW_PROC] = {"DefWindowProcA", 0, 4},
    [INIT_COMMON_CONTROLS] = {"InitCommonControls", 0, 0},
    [SET_WINDOW_POS] = {"SetWindowPos", 0, 7},
    [GET_LAST_ERROR] = {"GetLastError", 0, 0},
    [SET_LAST_ERROR] = {"SetLastError", 0, 1},
    [TLS_GET_VALUE] = {"TlsGetValue", 0, 1},
    [TIME_GET_TIME] = {"timeGetTime", 0, 0},
    [INTERLOCKED_INCREMENT] = {"InterlockedIncrement", 0, 1},
    [INTERLOCKED_DECREMENT] = {"InterlockedDecrement", 0, 1},
    [CREATE_FILE] = {"CreateFileA", 0, 7},
    [CREATE_DIRECTORY] = {"CreateDirectoryA", 0, 2},
    [DELETE_FILE] = {"DeleteFileA", 0, 1},
    [READ_FILE] = {"ReadFile", 0, 5},
    [WRITE_FILE] = {"WriteFile", 0, 5},
    [SET_FILE_POINTER] = {"SetFilePointer", 0, 4},
    [CLOSE_HANDLE] = {"CloseHandle", 0, 1},
    [FIND_FIRST_FILE] = {"FindFirstFileA", 0, 2},
    [FIND_NEXT_FILE] = {"FindNextFileA", 0, 2},
    [FIND_CLOSE] = {"FindClose", 0, 1},
    [FILE_TIME_LOCAL] = {"FileTimeToLocalFileTime", 0, 2},
    [FILE_TIME_SYSTEM] = {"FileTimeToSystemTime", 0, 2},
    [GET_TIME_ZONE_INFORMATION] = {"GetTimeZoneInformation", 0, 1},
    [REG_CREATE_KEY] = {"RegCreateKeyExA", 0, 9},
    [REG_OPEN_KEY] = {"RegOpenKeyExA", 0, 5},
    [REG_QUERY_VALUE] = {"RegQueryValueExA", 0, 6},
    [REG_SET_VALUE] = {"RegSetValueExA", 0, 6},
    [REG_CLOSE_KEY] = {"RegCloseKey", 0, 1},
    [DIRECT_DRAW_ENUMERATE] = {"DirectDrawEnumerateA", 0, 2},
    [DIRECT_DRAW_CREATE] = {"DirectDrawCreate", 0, 3},
    [GET_FILE_VERSION_INFO_SIZE] = {"GetFileVersionInfoSizeA", 0, 2},
    [GET_FILE_VERSION_INFO] = {"GetFileVersionInfoA", 0, 4},
    [QUERY_VERSION_VALUE] = {"VerQueryValueA", 0, 4},
    [GET_DRIVE_TYPE] = {"GetDriveTypeA", 0, 1},
    [GET_VOLUME_INFORMATION] = {"GetVolumeInformationA", 0, 8},
    [FORMAT_VERSION_QUERY] = {"wsprintfA", 0, 4},
    [CREATE_FONT] = {"CreateFontA", 0, 14},
    [DELETE_GDI_OBJECT] = {"DeleteObject", 0, 1},
    [CO_INITIALIZE] = {"CoInitialize", 0, 1},
    [CO_UNINITIALIZE] = {"CoUninitialize", 0, 0},
    [CO_CREATE_INSTANCE] = {"CoCreateInstance", 0, 5},
    [DIRECT_INPUT_CREATE] = {"DirectInputCreateA", 0, 4},
    [GET_KEY_NAME] = {"GetKeyNameTextA", 0, 3},
    [GET_COMPUTER_NAME] = {"GetComputerNameA", 0, 2},
    [PEEK_MESSAGE] = {"PeekMessageA", 0, 5},
    [GET_CURSOR_POS] = {"GetCursorPos", 0, 1},
    [SET_CURSOR_POS] = {"SetCursorPos", 0, 2},
    [MAP_VIRTUAL_KEY] = {"MapVirtualKeyA", 0, 2},
    [SMUSH_STARTUP] = {"SmushStartup", 0, 2},
    [SMUSH_SET_VOLUME] = {"SmushSetVolume", 0, 1},
    [SMUSH_PLAY] = {"SmushPlay", 0, 13},
    [SMUSH_SHUTDOWN] = {"SmushShutdown", 0, 0},
#if VITA_GOG_RACE_PLAY
    [SET_CONSOLE_TEXT_ATTRIBUTE] = {"SetConsoleTextAttribute", 0, 2},
    [WRITE_CONSOLE] = {"WriteConsoleA", 0, 5},
    [CREATE_EVENT] = {"CreateEventA", 0, 4},
    [SET_EVENT] = {"SetEvent", 0, 1},
    [CREATE_THREAD] = {"CreateThread", 0, 6},
    [TERMINATE_THREAD] = {"TerminateThread", 0, 2},
    [DELETE_CRITICAL_SECTION] = {"DeleteCriticalSection", 0, 1},
#endif
};

static const struct {
    unsigned import;
    uint32_t return_address;
    uint32_t args[4];
} expected_calls[] = {  // Without leading zeros: only return addresses of the start, no dispatch addresses (generator).
    {GET_VERSION,           0x4a0a8c, {0}},
    {HEAP_CREATE,           0x4a312f, {0, 0x1000, 0}},
    {VIRTUAL_ALLOC,         0x4a31a7, {0, RESERVATION_CAPACITY, MEM_RESERVE, PAGE_READWRITE}},
    {VIRTUAL_ALLOC,         0x4a31c0, {RESERVATION_BASE, 0x10000, MEM_COMMIT, PAGE_READWRITE}},
    {INIT_CRITICAL_SECTION, 0x4a164f, {0x00dfaae8}},
    {INIT_CRITICAL_SECTION, 0x4a1658, {0x00dfab18}},
    {INIT_CRITICAL_SECTION, 0x4a1661, {0x00dfab00}},
    {INIT_CRITICAL_SECTION, 0x4a1669, {0x00dfaad0}},
    {TLS_ALLOC,             0x4a3c4c, {0}},
    {ENTER_CRITICAL_SECTION, 0x4a16e3, {0x00dfab00}},
    {LEAVE_CRITICAL_SECTION, 0x4a1704, {0x00dfab00}},
    {TLS_SET_VALUE,         0x4a3c75, {0}}, // The second argument is allocated by the guest.
    {GET_CURRENT_THREAD_ID, 0x4a3c88, {0}},
    {HEAP_ALLOC,            0x49f332, {STARTUP_HEAP_HANDLE, 0, CRT_IO_SIZE}},
    {GET_STARTUP_INFO,      0x4a3e50, {0}}, // The output pointer is on the guest stack.
    {GET_STD_HANDLE,        0x4a3f91, {(uint32_t)STD_INPUT_HANDLE}},
    {GET_FILE_TYPE,         0x4a3f9f, {STD_HANDLE_BASE}},
    {GET_STD_HANDLE,        0x4a3f91, {(uint32_t)STD_OUTPUT_HANDLE}},
    {GET_FILE_TYPE,         0x4a3f9f, {STD_HANDLE_BASE + 1}},
    {GET_STD_HANDLE,        0x4a3f91, {(uint32_t)STD_ERROR_HANDLE}},
    {GET_FILE_TYPE,         0x4a3f9f, {STD_HANDLE_BASE + 2}},
    {SET_HANDLE_COUNT,      0x4a3fe4, {CRT_IO_ENTRIES}},
    {ENTER_CRITICAL_SECTION, 0x4a16e3, {0x00dfab00}},
    {LEAVE_CRITICAL_SECTION, 0x4a1704, {0x00dfab00}},
    {ENTER_CRITICAL_SECTION, 0x4a16e3, {0x00dfaae8}},
    {INIT_CRITICAL_SECTION, 0x4a16b9, {0}}, // The guest allocates the locale lock.
    {LEAVE_CRITICAL_SECTION, 0x4a1704, {0x00dfaae8}},
    {ENTER_CRITICAL_SECTION, 0x4a16e3, {0}}, // Enters the new locale lock.
    {GET_ACP,               0x4a53eb, {0}},
};

enum {
    IMPORT_COUNT = sizeof(imports) / sizeof(imports[0]),
    EXPECTED_CALL_COUNT = sizeof(expected_calls) / sizeof(expected_calls[0]),
    MAX_IMPORT_ARGS = 14,
    MAX_STARTUP_IMPORTS = 512,
};

static uint32_t (*const nls_exports[IMPORT_COUNT])(uc_engine *, const uint32_t *) = {
    [GET_CP_INFO] = win32_get_cp_info,
    [GET_STRING_TYPE] = win32_get_string_type,
    [MULTIBYTE_TO_WIDE] = win32_multibyte_to_wide,
    [MAP_STRING] = win32_map_string,
    [WIDE_TO_MULTIBYTE] = win32_wide_to_multibyte,
};

static const struct {
    const char *dll;
    uint16_t ordinal;
    Win32WindowCall call;
} window_exports[IMPORT_COUNT] = {
    [LOAD_ICON] = {"USER32.dll", 0, WIN32_WINDOW_LOAD_ICON},
    [LOAD_CURSOR] = {"USER32.dll", 0, WIN32_WINDOW_LOAD_CURSOR},
    [GET_STOCK_OBJECT] = {"GDI32.dll", 0, WIN32_WINDOW_GET_STOCK_OBJECT},
    [CREATE_FONT] = {"GDI32.dll", 0, WIN32_WINDOW_CREATE_FONT},
    [DELETE_GDI_OBJECT] = {"GDI32.dll", 0, WIN32_WINDOW_DELETE_OBJECT},
    [REGISTER_CLASS] = {"USER32.dll", 0, WIN32_WINDOW_REGISTER_CLASS},
    [FIND_WINDOW] = {"USER32.dll", 0, WIN32_WINDOW_FIND},
    [GET_SYSTEM_METRICS] = {"USER32.dll", 0, WIN32_WINDOW_GET_SYSTEM_METRICS},
    [CREATE_WINDOW] = {"USER32.dll", 0, WIN32_WINDOW_CREATE},
    [SHOW_WINDOW] = {"USER32.dll", 0, WIN32_WINDOW_SHOW},
    [UPDATE_WINDOW] = {"USER32.dll", 0, WIN32_WINDOW_UPDATE},
    [DEFAULT_WINDOW_PROC] = {"USER32.dll", 0, WIN32_WINDOW_DEFAULT_PROC},
    [INIT_COMMON_CONTROLS] = {"COMCTL32.dll", 17, WIN32_WINDOW_INIT_COMMON_CONTROLS},
    [SET_WINDOW_POS] = {"USER32.dll", 0, WIN32_WINDOW_SET_POS},
    [GET_KEY_NAME] = {"USER32.dll", 0, WIN32_WINDOW_GET_KEY_NAME},
    [PEEK_MESSAGE] = {"USER32.dll", 0, WIN32_WINDOW_PEEK_MESSAGE},
    [GET_CURSOR_POS] = {"USER32.dll", 0, WIN32_WINDOW_GET_CURSOR_POS},
    [SET_CURSOR_POS] = {"USER32.dll", 0, WIN32_WINDOW_SET_CURSOR_POS},
    [MAP_VIRTUAL_KEY] = {"USER32.dll", 0, WIN32_WINDOW_MAP_VIRTUAL_KEY},
};

static const struct {
    const char *dll;
    Win32FileCall file;
    Win32RegistryCall registry;
    Win32VersionCall version;
    bool caller_cleanup;
} system_exports[IMPORT_COUNT] = {
    [TIME_GET_TIME] = {.dll = "WINMM.dll"},
    [CREATE_FILE] = {.file = WIN32_FILES_CREATE},
    [CREATE_DIRECTORY] = {.file = WIN32_FILES_CREATE_DIRECTORY},
    [DELETE_FILE] = {.file = WIN32_FILES_DELETE},
    [READ_FILE] = {.file = WIN32_FILES_READ},
    [WRITE_FILE] = {.file = WIN32_FILES_WRITE},
    [SET_FILE_POINTER] = {.file = WIN32_FILES_SEEK},
    [CLOSE_HANDLE] = {.file = WIN32_FILES_CLOSE},
    [FIND_FIRST_FILE] = {.file = WIN32_FILES_FIND_FIRST},
    [FIND_NEXT_FILE] = {.file = WIN32_FILES_FIND_NEXT},
    [FIND_CLOSE] = {.file = WIN32_FILES_FIND_CLOSE},
    [FILE_TIME_LOCAL] = {.file = WIN32_FILES_TIME_LOCAL},
    [FILE_TIME_SYSTEM] = {.file = WIN32_FILES_TIME_SYSTEM},
    [GET_TIME_ZONE_INFORMATION] = {.file = WIN32_FILES_TIME_ZONE},
    [REG_CREATE_KEY] = {.dll = "ADVAPI32.dll", .registry = WIN32_REGISTRY_CREATE},
    [REG_OPEN_KEY] = {.dll = "ADVAPI32.dll", .registry = WIN32_REGISTRY_OPEN},
    [REG_QUERY_VALUE] = {.dll = "ADVAPI32.dll", .registry = WIN32_REGISTRY_QUERY},
    [REG_SET_VALUE] = {.dll = "ADVAPI32.dll", .registry = WIN32_REGISTRY_SET},
    [REG_CLOSE_KEY] = {.dll = "ADVAPI32.dll", .registry = WIN32_REGISTRY_CLOSE},
    [DIRECT_DRAW_ENUMERATE] = {.dll = "DDRAW.dll"},
    [DIRECT_DRAW_CREATE] = {.dll = "DDRAW.dll"},
    [GET_FILE_VERSION_INFO_SIZE] = {.dll = "VERSION.dll", .version = WIN32_VERSION_SIZE},
    [GET_FILE_VERSION_INFO] = {.dll = "VERSION.dll", .version = WIN32_VERSION_READ},
    [QUERY_VERSION_VALUE] = {.dll = "VERSION.dll", .version = WIN32_VERSION_QUERY},
    [GET_DRIVE_TYPE] = {.file = WIN32_FILES_DRIVE_TYPE},
    [GET_VOLUME_INFORMATION] = {.file = WIN32_FILES_VOLUME_INFORMATION},
    [FORMAT_VERSION_QUERY] = {.dll = "USER32.dll", .caller_cleanup = true},
    [SMUSH_STARTUP] = {.dll = "Smush.dll", .caller_cleanup = true},
    [SMUSH_SET_VOLUME] = {.dll = "Smush.dll", .caller_cleanup = true},
    [SMUSH_PLAY] = {.dll = "Smush.dll", .caller_cleanup = true},
    [SMUSH_SHUTDOWN] = {.dll = "Smush.dll", .caller_cleanup = true},
    [CO_INITIALIZE] = {.dll = "OLE32.dll"},
    [CO_UNINITIALIZE] = {.dll = "OLE32.dll"},
    [CO_CREATE_INSTANCE] = {.dll = "OLE32.dll"},
    [DIRECT_INPUT_CREATE] = {.dll = "DINPUT.dll"},
};

_Static_assert(IMPORT_COUNT * IMPORT_STRIDE < PAGE_SIZE, "Win32 import and callback page capacity");

static uint32_t import_address(unsigned index)
{
    return IMPORT_BASE + index * IMPORT_STRIDE;
}

typedef struct {
    const char *dll_name;
    const char *name;
    uint32_t iat_address;
    uint16_t ordinal;
    uint8_t dll_length;
    uint8_t name_length;
} UnimplementedImport;

typedef struct {
    UnimplementedImport entries[MAX_UNIMPLEMENTED_IMPORTS];
    unsigned count;
} UnimplementedImports;

static unsigned pe_import_name_length(const uint8_t *image, uint32_t rva)
{
    if (rva >= IMAGE_SIZE) {
        return 0;
    }
    size_t available = IMAGE_SIZE - rva;
    size_t capacity = available < MAX_PE_IMPORT_NAME ? available : MAX_PE_IMPORT_NAME;
    const uint8_t *end = memchr(image + rva, 0, capacity);
    return end == NULL ? 0 : (unsigned)(end - (image + rva));
}

static bool matches_export(const UnimplementedImport *import, unsigned index)
{
    const char *dll = window_exports[index].dll;
    if (dll == NULL) {
        dll = system_exports[index].dll;
    }
    if (strcasecmp(import->dll_name, dll == NULL ? "KERNEL32.dll" : dll) != 0) {
        return false;
    }
    return import->name != NULL ? strcmp(import->name, imports[index].name) == 0
        : window_exports[index].ordinal != 0 && import->ordinal == window_exports[index].ordinal;
}

static bool bind_win32_imports(uint8_t *image, FILE *log, UnimplementedImports *unimplemented)
{
    uint32_t optional = read_le32(image + 0x3c) + 24;
    uint32_t directory_rva = read_le32(image + optional + 104);
    uint32_t directory_size = read_le32(image + optional + 108);
    if (read_le32(image + optional + 92) < 2 || directory_rva == 0
        || directory_rva > IMAGE_SIZE || directory_size > IMAGE_SIZE - directory_rva) {
        return false;
    }

    // This export is resolved by GetProcAddress during the CRT's x87 setup.
    bool bound[IMPORT_COUNT] = {[IS_PROCESSOR_FEATURE_PRESENT] = true};
    for (uint32_t offset = 0; offset + 20 <= directory_size; offset += 20) {
        const uint8_t *entry = image + directory_rva + offset;
        uint32_t lookup = read_le32(entry);
        uint32_t dll_name = read_le32(entry + 12);
        uint32_t iat = read_le32(entry + 16);
        if (dll_name == 0) {
            break;
        }
        unsigned dll_length = pe_import_name_length(image, dll_name);
        if (dll_length == 0) {
            return false;
        }
        if (lookup == 0) {
            lookup = iat;
        }
        if (lookup == 0 || iat == 0) {
            return false;
        }
        for (;;) {
            if (lookup > IMAGE_SIZE - 4 || iat > IMAGE_SIZE - 4) {
                return false;
            }
            uint32_t name = read_le32(image + lookup);
            if (name == 0) {
                break;
            }
            uint32_t target = 0;
            UnimplementedImport metadata = {
                .dll_name = (const char *)image + dll_name,
                .dll_length = (uint8_t)dll_length,
                .iat_address = IMAGE_BASE + iat,
            };
            if (name & UINT32_C(0x80000000)) {
                metadata.ordinal = (uint16_t)name;
            } else {
                // Named entries start with a 16-bit hint.
                unsigned length = pe_import_name_length(image, name + 2);
                if (length == 0) {
                    return false;
                }
                metadata.name = (const char *)image + name + 2;
                metadata.name_length = (uint8_t)length;
            }
            for (unsigned i = 0; i < IMPORT_COUNT; ++i) {
                if (matches_export(&metadata, i)) {
                    target = import_address(i);
                    bound[i] = true;
                    break;
                }
            }
            if (target == 0) {
                if (unimplemented->count >= MAX_UNIMPLEMENTED_IMPORTS) {
                    fputs("error=unimplemented_import_capacity\n", log);
                    return false;
                }
                target = UNIMPLEMENTED_IMPORT_BASE + unimplemented->count;
                unimplemented->entries[unimplemented->count++] = metadata;
            }
            write_le32(image + iat, target);
            lookup += 4;
            iat += 4;
        }
    }
    for (unsigned i = 0; i < IMPORT_COUNT; ++i) {
        if (!bound[i]) {
            fprintf(log, "missing_import=%s\n", imports[i].name);
            return false;
        }
    }
    return true;
}

static bool check(FILE *log, const char *step, uc_err status)
{
    if (status == UC_ERR_OK) {
        return true;
    }
    fprintf(log, "error=%s code=%d detail=%s\n", step, status, uc_strerror(status));
    return false;
}

static bool setup_guest(uc_engine *uc, uint8_t *image, FILE *log)
{
    // 32-bit flat code/data segments and a byte-granular FS segment for the TEB.
    const uint64_t gdt[] = {
        0, UINT64_C(0x00cf9b000000ffff), UINT64_C(0x00cf93000000ffff),
        UINT64_C(0x0040930000000000) | ((uint64_t)(TEB_BASE & 0xffff) << 16)
            | ((uint64_t)(TEB_BASE & 0xff0000) << 16)
            | ((uint64_t)(TEB_BASE & 0xff000000) << 32) | (PAGE_SIZE - 1),
    };
    const uc_x86_mmr gdtr = {.base = GDT_BASE, .limit = sizeof(gdt) - 1};
    const uint16_t cs = 8, data = 16, fs = 24;
    const uint32_t esp = STACK_TOP - 4;
    const uint32_t tib[] = {UINT32_MAX, STACK_TOP, STACK_BASE};
    const uint32_t thread_id = STARTUP_THREAD_ID;
    const uint32_t rw = UC_PROT_READ | UC_PROT_WRITE;
#if VITA_GOG_RACE_TICK
    race_tick_share(uc, IMAGE_BASE, image, IMAGE_SIZE, STACK_BASE);
#endif
    return check(log, "map_image", uc_mem_map_ptr(uc, IMAGE_BASE, IMAGE_SIZE, UC_PROT_ALL, image))
        && check(log, "map_stack", map_game_memory(uc, STACK_BASE, STACK_SIZE, rw))
        && check(log, "map_teb_gdt", map_game_memory(uc, TEB_BASE, 2 * PAGE_SIZE, rw))
        && check(log, "map_window_scratch", uc_mem_map(uc, WIN32_WINDOW_SCRATCH, PAGE_SIZE, rw))
        && check(log, "map_command_line", uc_mem_map(uc, COMMAND_LINE_BASE, PAGE_SIZE, UC_PROT_READ))
        && check(log, "write_command_line",
            uc_mem_write(uc, COMMAND_LINE_BASE, guest_command_line, sizeof(guest_command_line)))
        && check(log, "write_start_option", uc_mem_write(uc, COMMAND_LINE_BASE + sizeof(guest_command_line)
            - sizeof(GUEST_START_OPTION), guest_start_option(), sizeof(GUEST_START_OPTION)))
        && check(log, "write_gdt", uc_mem_write(uc, GDT_BASE, gdt, sizeof(gdt)))
        && check(log, "write_teb", uc_mem_write(uc, TEB_BASE, tib, sizeof(tib)))
        && check(log, "write_thread_id",
            uc_mem_write(uc, TEB_BASE + TEB_THREAD_ID, &thread_id, sizeof(thread_id)))
        && check(log, "gdtr", uc_reg_write(uc, UC_X86_REG_GDTR, &gdtr))
        && check(log, "cs", uc_reg_write(uc, UC_X86_REG_CS, &cs))
        && check(log, "ds", uc_reg_write(uc, UC_X86_REG_DS, &data))
        && check(log, "es", uc_reg_write(uc, UC_X86_REG_ES, &data))
        && check(log, "ss", uc_reg_write(uc, UC_X86_REG_SS, &data))
        && check(log, "fs", uc_reg_write(uc, UC_X86_REG_FS, &fs))
        && check(log, "esp", uc_reg_write(uc, UC_X86_REG_ESP, &esp));
}

typedef struct GuestAllocation {
    uint32_t offset;
    uint32_t size;
    struct GuestAllocation *next;
} GuestAllocation;

typedef struct {
    uint32_t capacity;
    uint32_t committed;
    GuestAllocation *allocations;
} GuestHeap;

typedef struct {
    Win32WindowCallback kind;
    Win32GuestCallback generic;
    uint32_t guest_pc;
    uint32_t guest_sp;
    uint32_t result;
} WindowContinuation;

#if VITA_GOG_RACE_PLAY
typedef enum {
    ACCOUNT_HOST, ACCOUNT_GUEST, ACCOUNT_BRIDGE, ACCOUNT_TICK, ACCOUNT_VIEWPORT, ACCOUNT_LIST,
    ACCOUNT_ANIMATION, ACCOUNT_DOMAINS,
} FrameDomain;

enum { MENU_PRELUDE, MENU_UPDATE, MENU_RENDER, MENU_CONTROLS, MENU_NETWORK, MENU_CURSOR, MENU_MOUSE, MENU_SPANS };

typedef struct {
    uint64_t elapsed[ACCOUNT_DOMAINS], boundary;
    FrameDomain current;
    uint64_t menu_begin[MENU_SPANS], menu_elapsed[MENU_SPANS];
    unsigned count, menu_count;
    struct {
        int32_t screen;
        uint64_t presented, graphics, win32;
        uint32_t batches, triangles, time_calls, textures, reads;
        uint64_t phases[ACCOUNT_DOMAINS];
        uint64_t outer[MENU_SPANS];
        bool tick_arm;
    } menu[768];
    uint64_t frame_us[8000][ACCOUNT_DOMAINS];
} LapAccount;
#endif

typedef struct {
    FILE *log;
    const UnimplementedImports *unimplemented;
    unsigned reached;
    uint32_t reserved_size;
    uint32_t committed_size;
    uint32_t tls_slots_allocated;
    uint32_t locale_lock;
    uint32_t environment;
    uint32_t stopped_import;
    bool guest_menu_exited;
    uint64_t guest_started, guest_last_report;
    uint64_t films_us;  // spent in films on this thread; movie_start_us has those beside the loading
    uint64_t graphics_host_us;
    uint64_t graphics_last_sample_us;
    uint64_t win32_host_us, win32_last_sample_us;
    UnicornVitaProfile jit_last_sample;
    unsigned graphics_last_sample_frames;
    unsigned progress_calls;
    unsigned timer_calls;
    unsigned com_initializations;
    unsigned import_calls[IMPORT_COUNT];
    unsigned draw_method_calls[WIN32_DRAW_INTERFACE_COUNT][WIN32_DRAW_METHOD_SLOTS];
    unsigned draw_method_errors;
    bool log_import;
#if VITA_GOG_RACE_PLAY
    LapAccount *lap_account;
    uint64_t boonta_occlusion_started;
    struct {
        unsigned sample;
        uint64_t began;
    } producer_sound, producer_outer_list, producer_occlusion;
    bool occlusion_audit, audio_tail_trace, audio_draw_prefix;
    uint64_t audio_draw_began;
    unsigned audio_draw_published;
    Win32WaveInfo registered_wave, *pending_wave;
    unsigned native_waves, missing_waves, searched_waves;  // searched_waves: 11.43, on_search_wave
    uint64_t first_wave_us, last_wave_us;
    bool cached_paths_reported;
#endif
    GuestHeap win32_heap;
    Win32Files files;
    Win32Registry registry;
    Win32VersionInfo version;
    Win32Window window;
    Win32Draw draw;
    Win32Input input;
    VitaGraphics graphics;
    WindowContinuation window_continuation;
    bool mismatch;
    bool command_line_read;
    bool inside_win_main;
    bool original_vehicle_session;
#if VITA_GOG_RACE_PLAY && VITA_GOG_FACE_PACK
    bool face_present_pending, face_present_detail;
#endif
    unsigned callback_depth;
} Probe;

#if VITA_GOG_RACE_PLAY
static FrameDomain account_domain(Probe *probe, FrameDomain next)
{
    LapAccount *account = probe->lap_account;
    if (!account) return ACCOUNT_HOST;
    const uint64_t now = sceKernelGetSystemTimeWide();
    if (account->boundary) account->elapsed[account->current] += now - account->boundary;
    const FrameDomain prior = account->current;
    account->current = next;
    account->boundary = now;
    return prior;
}

enum { BOONTA_OCCLUSION_CALL = 0x00445a10, BOONTA_OCCLUSION_RETURN = 0x00445a15 };

static void measure_boonta_occlusion(uc_engine *uc, uint64_t pc, uint32_t size, void *user)
{
    (void)uc;
    (void)size;
    Probe *probe = user;
    const unsigned frame = race_tick_boonta_frame();
    if (!frame || frame > 128) return;
    const uint64_t now = sceKernelGetSystemTimeWide();
    if (pc == BOONTA_OCCLUSION_CALL) {
        probe->boonta_occlusion_started = now;
    } else if (probe->boonta_occlusion_started) {
        fprintf(probe->log, "boonta_pre_viewport_occlusion frame=%u elapsed_us=%" PRIu64 "\n",
            frame, now - probe->boonta_occlusion_started);
        probe->boonta_occlusion_started = 0;
    }
}

static void report_occlusion_state(uc_engine *uc, FILE *log)
{
    enum { COVERAGE = 0x00e9a3c0, PODS = 0x00e9a7e0, STREAKS = 0x00e99d80,
        SPRITES = 0x00e9a8e0, SPRITE_COUNT = 0x0050c088 };
    const unsigned frame = race_tick_boonta_frame();
    if (frame != 9 && frame != 13 && frame != 65 && (frame < 102 || frame > 105)) return;
    uint32_t sun[2], pods[20], streaks[40], sprites[32], count;
    if (uc_mem_read(uc, COVERAGE, sun, sizeof(sun)) != UC_ERR_OK
        || uc_mem_read(uc, PODS, pods, sizeof(pods)) != UC_ERR_OK
        || uc_mem_read(uc, STREAKS, streaks, sizeof(streaks)) != UC_ERR_OK
        || uc_mem_read(uc, SPRITE_COUNT, &count, sizeof(count)) != UC_ERR_OK || count > 32
        || (count && uc_mem_read(uc, SPRITES, sprites, count * sizeof(*sprites)) != UC_ERR_OK)) {
        fprintf(log, "hud_occlusion_state frame=%u status=unavailable\n", frame);
        return;
    }
    fprintf(log, "hud_occlusion_state frame=%u sun=%" PRIu32 ",%" PRIu32 " sprites=%" PRIu32,
        frame, sun[0], sun[1], count);
    const uint32_t *const arrays[] = {pods, streaks, sprites};
    const unsigned lengths[] = {20, 40, count};
    for (unsigned array = 0; array < 3; ++array) {
        fputc(' ', log);
        for (unsigned i = 0; i < lengths[array]; ++i)
            fprintf(log, "%s%08" PRIx32, i ? "," : "", arrays[array][i]);
    }
    fputc('\n', log);
}

static void measure_producer_guest_tail(uc_engine *uc, uint64_t pc, uint32_t size, void *user)
{
    (void)size;
    Probe *probe = user;
    if (pc == BOONTA_OCCLUSION_CALL) {
        probe->producer_occlusion.sample = render_thread_producer_sample();
        probe->producer_occlusion.began = render_thread_producer_span(probe->producer_occlusion.sample, PRODUCER_OCCLUSION, 0);
    } else if (pc == BOONTA_OCCLUSION_RETURN) {
        if (probe->producer_occlusion.began)
            render_thread_producer_span(probe->producer_occlusion.sample, PRODUCER_OCCLUSION, probe->producer_occlusion.began);
        probe->producer_occlusion.began = 0;
        if (probe->occlusion_audit) report_occlusion_state(uc, probe->log);
    } else if (pc == 0x00445a40) {
        if (probe->audio_tail_trace) vita_audio_trace_begin(render_thread_last_frame() + 1);
        if (probe->audio_draw_prefix) probe->audio_draw_began = sceKernelGetSystemTimeWide();
        probe->producer_sound.sample = render_thread_producer_sample();
        probe->producer_sound.began = render_thread_producer_span(probe->producer_sound.sample, PRODUCER_SOUND, 0);
    } else if (pc == 0x00445a45) {
        if (probe->audio_tail_trace) vita_audio_trace_end();
        probe->audio_draw_began = 0;
        if (probe->producer_sound.began)
            render_thread_producer_span(probe->producer_sound.sample, PRODUCER_SOUND, probe->producer_sound.began);
        probe->producer_sound.began = 0;
    } else if (pc == 0x00423719 || pc == 0x004074cd) {
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
        face_list_outer_tail(true);
#endif
        probe->producer_outer_list.sample = render_thread_producer_sample();
        if (probe->producer_outer_list.sample) {
            uint32_t count = UINT32_MAX;
            uc_mem_read(uc, 0x006930c8, &count, sizeof(count));
            render_thread_outer_list_event(probe->producer_outer_list.sample, 0, count);
        }
        probe->producer_outer_list.began = render_thread_producer_span(probe->producer_outer_list.sample, PRODUCER_OUTER_LIST, 0);
    } else if (pc == 0x0042371e || pc == 0x004074d2) {
        if (probe->producer_outer_list.sample) {
            uint32_t count = UINT32_MAX;
            uc_mem_read(uc, 0x00af30d8, &count, sizeof(count));
            render_thread_outer_list_event(probe->producer_outer_list.sample, 1, count);
        }
    } else {
        render_thread_outer_list_event(probe->producer_outer_list.sample, 2, 0);
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
        face_list_outer_tail(false);
#endif
        if (probe->producer_outer_list.began)
            render_thread_producer_span(probe->producer_outer_list.sample, PRODUCER_OUTER_LIST, probe->producer_outer_list.began);
        probe->producer_outer_list.began = 0;
    }
}

static bool install_producer_guest_tail(uc_engine *uc, Probe *probe)
{
    // Use the same surrounding guest calls for the ARM and Unicorn paths.
    static const uint32_t sites[] = {BOONTA_OCCLUSION_CALL, BOONTA_OCCLUSION_RETURN, 0x00445a40, 0x00445a45,
        0x00423719, 0x0042371e, 0x00423723, 0x004074cd, 0x004074d2, 0x004074d7};
    for (unsigned i = 0; i < sizeof(sites) / sizeof(*sites); ++i) {
        uc_hook hook;
        if (uc_hook_add(uc, &hook, UC_HOOK_CODE, measure_producer_guest_tail, probe, sites[i], sites[i]) != UC_ERR_OK)
            return false;
    }
    return true;
}

static bool install_boonta_occlusion_timing(uc_engine *uc, Probe *probe)
{
    uc_hook begin, end;
    return uc_hook_add(uc, &begin, UC_HOOK_CODE, measure_boonta_occlusion, probe,
            BOONTA_OCCLUSION_CALL, BOONTA_OCCLUSION_CALL) == UC_ERR_OK
        && uc_hook_add(uc, &end, UC_HOOK_CODE, measure_boonta_occlusion, probe,
            BOONTA_OCCLUSION_RETURN, BOONTA_OCCLUSION_RETURN) == UC_ERR_OK;
}

static const uint32_t menu_span_pc[MENU_SPANS][2] = {
    {0x00423592, 0x004235a6},
    {0x004235af, 0x004235b4},
    {0x004236fe, 0x00423703},
    {0x00423592, 0x00423597}, // swrControl_ProcessInputs
    {0x00423597, 0x0042359c}, // swrMain_UpdateNetworkTick
    {0x0042359c, 0x004235a1}, // swrSprite_DisplayCursor
    {0x004235a1, 0x004235a6}, // swrUI_ProcessMouse
};

static void measure_menu_span(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)uc;
    (void)size;
    LapAccount *account = ((Probe *)user)->lap_account;
    const uint64_t now = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < MENU_SPANS; ++i) {
        if (address == menu_span_pc[i][0]) account->menu_begin[i] = now;
        if (address == menu_span_pc[i][1] && account->menu_begin[i]) {
            account->menu_elapsed[i] += now - account->menu_begin[i];
            account->menu_begin[i] = 0;
        }
    }
}

static bool install_menu_timing(uc_engine *uc, Probe *probe)
{
    uint32_t installed[2 * MENU_SPANS];
    unsigned count = 0;
    for (unsigned i = 0; i < MENU_SPANS; ++i) {
        for (unsigned end = 0; end < 2; ++end) {
            const uint32_t address = menu_span_pc[i][end];
            unsigned j = 0;
            while (j < count && installed[j] != address) ++j;
            if (j < count) continue;
            installed[count++] = address;
            uc_hook hook;
            if (uc_hook_add(uc, &hook, UC_HOOK_CODE, measure_menu_span, probe, address, address) != UC_ERR_OK)
                return false;
        }
    }
    return true;
}

static void report_guest_heap_stage(Probe *probe, uc_engine *uc)
{
    static int32_t prior_screen = INT32_MIN;
    static unsigned prior_load;
    const int32_t screen = race_drive_menu_screen(uc);
    const unsigned load = race_drive_load_count();
    if (prior_screen == screen && load == prior_load) return;
    prior_screen = screen;
    prior_load = load;
    const GuestHeap *heap = &probe->win32_heap;
    uint32_t used = 0, end = 0, largest = 0;
    for (const GuestAllocation *allocation = heap->allocations; allocation; allocation = allocation->next) {
        if (allocation->offset - end > largest) largest = allocation->offset - end;
        used += allocation->size;
        end = allocation->offset + allocation->size;
    }
    if (heap->capacity - end > largest) largest = heap->capacity - end;
    fprintf(probe->log, "guest_heap_stage screen=%d race_load=%u win32_capacity=%" PRIu32 " win32_committed=%" PRIu32
        " win32_used=%" PRIu32 " largest_virtual_gap=%" PRIu32 " game_reserved=%" PRIu32 " game_committed=%" PRIu32 "\n",
        screen, load, heap->capacity, heap->committed, used, largest, probe->reserved_size, probe->committed_size);
}

static bool picture_limit_off;  // marker picture-limit-off: as many pictures as it can, as until 11.93

static void limit_pictures(uc_engine *uc, FILE *log, const Win32Input *input, unsigned color_clears)
{
    static PictureLimit limit;
    static unsigned reported;
    if (picture_limit_off) return;
    const uint32_t wait = picture_limit_wait(&limit, sceKernelGetSystemTimeWide(),
        input->state_reads + input->event_reads + input->joystick_reads);
    if (wait) sceKernelDelayThread(wait);
    if (limit.pictures - reported < (gog_diagnostics ? 512 : 4096)) return;
    reported = limit.pictures;
    fprintf(log, "picture_limit screen=%" PRId32 " load=%u pictures=%" PRIu32 " waits=%" PRIu32 " waited_us=%" PRIu64
        " menu_color_clears=%u\n", race_drive_menu_screen(uc), race_drive_load_count(), limit.pictures, limit.waits, limit.waited_us,
        color_clears);
}

static void account_present(Probe *probe, uc_engine *uc)
{
    report_guest_heap_stage(probe, uc);
    LapAccount *account = probe->lap_account;
    if (!account) return;
    account_domain(probe, account->current);
    const bool driving = probe->input.drive_override || (race_drive_manual_path_test() && probe->input.race_active);
    if (!driving && account->menu_count < 768) {
        const unsigned index = account->menu_count++;
        account->menu[index].screen = race_drive_menu_screen(uc);
        account->menu[index].presented = account->boundary;
        account->menu[index].graphics = probe->graphics_host_us;
        account->menu[index].win32 = probe->win32_host_us;
        account->menu[index].batches = probe->draw.drawn_batches;
        account->menu[index].triangles = probe->draw.drawn_triangles;
        account->menu[index].time_calls = probe->timer_calls;
        account->menu[index].textures = probe->draw.loaded_textures;
        account->menu[index].reads = probe->import_calls[READ_FILE];
        memcpy(account->menu[index].phases, account->elapsed, sizeof(account->elapsed));
        memcpy(account->menu[index].outer, account->menu_elapsed, sizeof(account->menu_elapsed));
        account->menu[index].tick_arm = race_tick_menu_tick_active();
    }
    if (driving && account->count < 8000) {
        memcpy(account->frame_us[account->count++], account->elapsed, sizeof(account->elapsed));
    }
    memset(account->elapsed, 0, sizeof(account->elapsed));
    memset(account->menu_elapsed, 0, sizeof(account->menu_elapsed));
}

static void report_lap_account(Probe *probe)
{
    LapAccount *account = probe->lap_account;
    if (!account) return;
    for (unsigned i = 0; i < account->count; ++i) {
        const uint64_t *time = account->frame_us[i];
        fprintf(probe->log, "breakdown_frame=%u host_us=%" PRIu64 " guest_us=%" PRIu64
            " bridge_us=%" PRIu64 " tick_us=%" PRIu64 " viewport_us=%" PRIu64 " list_us=%" PRIu64 "\n",
            i + 1, time[ACCOUNT_HOST], time[ACCOUNT_GUEST], time[ACCOUNT_BRIDGE], time[ACCOUNT_TICK],
            time[ACCOUNT_VIEWPORT], time[ACCOUNT_LIST]);
    }
    for (unsigned i = 1; i < account->menu_count; ++i) {
        const uint64_t *time = account->menu[i].phases;
        fprintf(probe->log, "menu_frame=%u screen=%" PRId32 " previous_screen=%" PRId32
            " at_us=%" PRIu64 " elapsed_us=%" PRIu64 " graphics_us=%" PRIu64 " win32_us=%" PRIu64
            " batches=%u triangles=%u time_calls=%u textures=%u reads=%u host_us=%" PRIu64 " guest_us=%" PRIu64
            " bridge_us=%" PRIu64 " tick_us=%" PRIu64 " viewport_us=%" PRIu64 " list_us=%" PRIu64 " animation_us=%" PRIu64 "\n",
            i + 1, account->menu[i].screen, account->menu[i-1].screen, account->menu[i].presented,
            account->menu[i].presented - account->menu[i-1].presented,
            account->menu[i].graphics - account->menu[i-1].graphics,
            account->menu[i].win32 - account->menu[i-1].win32,
            account->menu[i].batches - account->menu[i-1].batches,
            account->menu[i].triangles - account->menu[i-1].triangles,
            account->menu[i].time_calls - account->menu[i-1].time_calls,
            account->menu[i].textures - account->menu[i-1].textures,
            account->menu[i].reads - account->menu[i-1].reads,
            time[ACCOUNT_HOST], time[ACCOUNT_GUEST], time[ACCOUNT_BRIDGE], time[ACCOUNT_TICK],
            time[ACCOUNT_VIEWPORT], time[ACCOUNT_LIST], time[ACCOUNT_ANIMATION]);
        if (race_drive_menu_tick_trial() || race_drive_mesh_diagnostics()) {
            const uint64_t *spans = account->menu[i].outer;
            fprintf(probe->log, "menu_outer frame=%u screen=%" PRId32 " tick=%s prelude_us=%" PRIu64
                " update_us=%" PRIu64 " render_us=%" PRIu64 " controls_us=%" PRIu64
                " network_us=%" PRIu64 " cursor_us=%" PRIu64 " mouse_us=%" PRIu64 "\n",
                i + 1, account->menu[i].screen, account->menu[i].tick_arm ? "arm" : "guest",
                spans[MENU_PRELUDE], spans[MENU_UPDATE], spans[MENU_RENDER],
                spans[MENU_CONTROLS], spans[MENU_NETWORK], spans[MENU_CURSOR], spans[MENU_MOUSE]);
        }
    }
    free(account);
    probe->lap_account = NULL;
}

enum { SESSION_SAMPLES = 128 };
typedef struct {
    uint64_t elapsed_us, requested_bytes;
    uint32_t calls, max_us, failed, file_status;
} SessionImport;

typedef struct {
    uint64_t at_us, graphics_us;
    unsigned frames;
    uint32_t heap_committed;
    bool racing;
    RaceMemoryProfile memory;
    SessionImport imports[IMPORT_COUNT];
} SessionSample;

static SessionSample session_samples[SESSION_SAMPLES];
static unsigned session_sample;
static uint64_t session_started;
static bool session_profile;

static void sample_session(const Probe *probe, uint64_t now)
{
    SessionSample *sample = &session_samples[session_sample];
    sample->at_us = now - session_started;
    sample->graphics_us = probe->graphics_host_us;
    sample->frames = probe->draw.gpu_frames;
    sample->heap_committed = probe->win32_heap.committed;
    sample->racing = probe->input.race_active;
    sample->memory = race_tick_memory_profile();
    if (session_sample + 1 < SESSION_SAMPLES) {
        ++session_sample;
    }
}

static void report_session(FILE *log)
{
    uint64_t previous_us = 0;
    for (unsigned n = 0; n < SESSION_SAMPLES && session_samples[n].at_us; ++n) {
        const SessionSample *sample = &session_samples[n];
        const RaceMemoryProfile *memory = &sample->memory;
        fprintf(log, "session_window=%u from_us=%" PRIu64 " to_us=%" PRIu64
            " frames=%u racing=%u graphics_total_us=%" PRIu64 " heap_committed=%" PRIu32 "\n",
            n, previous_us, sample->at_us, sample->frames, sample->racing,
            sample->graphics_us, sample->heap_committed);
        fprintf(log, "session_arm_memory window=%u read_fallback=%" PRIu32 " write_fallback=%" PRIu32
            " read_bytes=%" PRIu64 " write_bytes=%" PRIu64 " last_read=%08" PRIx32 " last_write=%08" PRIx32 "\n",
            n, memory->reads, memory->writes, memory->read_bytes, memory->write_bytes,
            memory->last_read, memory->last_write);
        for (unsigned id = 0; id < IMPORT_COUNT; ++id) {
            const SessionImport *event = &sample->imports[id];
            if (event->calls) {
                fprintf(log, "session_api window=%u name=%s calls=%" PRIu32 " total_us=%" PRIu64
                    " max_us=%" PRIu32 " host_failed=%" PRIu32 " file_status=%" PRIu32
                    " requested_bytes=%" PRIu64 "\n",
                    n, imports[id].name, event->calls, event->elapsed_us, event->max_us,
                    event->failed, event->file_status, event->requested_bytes);
            }
        }
        previous_us = sample->at_us;
    }
    fputs("session_profile=complete\n", log);
}
#endif

static uint32_t align_up(uint32_t size, uint32_t alignment)
{
    return (size + alignment - 1) & ~(alignment - 1);
}

static bool commit_guest_pages(uc_engine *uc, FILE *log, uint32_t base,
    uint32_t *committed, uint32_t end)
{
    if (end <= *committed) {
        return true;
    }
    uc_err status;
#if VITA_GOG_RACE_PLAY
    if (base == WIN32_HEAP_BASE && (!race_drive_benchmark()
        || race_drive_benchmark_play() || race_drive_benchmark_heap())) {
        status = race_tick_map_heap(uc, base, WIN32_HEAP_CAPACITY, *committed, end);
    } else
#endif
    status = map_game_memory(uc, base + *committed, end - *committed, UC_PROT_READ | UC_PROT_WRITE);
    if (!check(log, "commit_guest_pages", status)) {
        return false;
    }
    *committed = end;
    return true;
}

static uint32_t virtual_alloc(uc_engine *uc, Probe *probe, const uint32_t *args)
{
    uint32_t address = args[0], size = args[1], type = args[2], protection = args[3];
    // This startup path uses one reservation and commits a contiguous prefix.
    if (size == 0 || size > RESERVATION_CAPACITY || (size & (PAGE_SIZE - 1))
        || (address & (PAGE_SIZE - 1)) || protection != PAGE_READWRITE) {
        return 0;
    }
    if (type == MEM_RESERVE && address == 0 && probe->reserved_size == 0) {
        probe->reserved_size = size;
        return RESERVATION_BASE;
    }
    if (type != MEM_COMMIT || address < RESERVATION_BASE) {
        return 0;
    }
    uint32_t offset = address - RESERVATION_BASE;
    if (offset > probe->committed_size || offset + size > probe->reserved_size) {
        return 0;
    }
    return commit_guest_pages(uc, probe->log, RESERVATION_BASE, &probe->committed_size, offset + size)
        ? address : 0;
}

static uint32_t create_win32_heap(uc_engine *uc, Probe *probe, const uint32_t *args)
{
    GuestHeap *heap = &probe->win32_heap;
    uint32_t initial = args[1] == 0 ? PAGE_SIZE : args[1];
    uint32_t capacity = args[2] == 0 ? WIN32_HEAP_CAPACITY : args[2];
    if (heap->capacity != 0 || args[0] != 0 || capacity > WIN32_HEAP_CAPACITY || initial > capacity) {
        return 0;
    }
    if (!commit_guest_pages(uc, probe->log, WIN32_HEAP_BASE, &heap->committed, align_up(initial, PAGE_SIZE))) {
        return 0;
    }
    heap->capacity = align_up(capacity, PAGE_SIZE);
    return STARTUP_HEAP_HANDLE;
}

static uint32_t allocate_win32_heap(uc_engine *uc, Probe *probe, const uint32_t *args)
{
    GuestHeap *heap = &probe->win32_heap;
    uint32_t flags = args[1], size = args[2] == 0 ? 1 : args[2];
    if (args[0] != STARTUP_HEAP_HANDLE || (flags & ~(HEAP_NO_SERIALIZE | HEAP_ZERO_MEMORY))
        || size > heap->capacity) {
        return 0;
    }
    uint32_t span = align_up(size, HEAP_ALIGNMENT);
    uint32_t offset = 0;
    GuestAllocation **link = &heap->allocations;
    while (*link != NULL && (*link)->offset - offset < span) {
        offset = (*link)->offset + (*link)->size;
        link = &(*link)->next;
    }
    uint32_t end = offset + span;
    if (end > heap->capacity) {
        return 0;
    }
    uint32_t commit_end = align_up(end, WIN32_HEAP_COMMIT_STEP);
    if (commit_end > heap->capacity) {
        commit_end = heap->capacity;
    }
    if (!commit_guest_pages(uc, probe->log, WIN32_HEAP_BASE, &heap->committed, commit_end)) {
        return 0;
    }
    uint32_t address = WIN32_HEAP_BASE + offset;
    if (flags & HEAP_ZERO_MEMORY) {
        static const uint8_t zeros[PAGE_SIZE];
        for (uint32_t offset = 0; offset < size; offset += PAGE_SIZE) {
            uint32_t length = size - offset < PAGE_SIZE ? size - offset : PAGE_SIZE;
            if (!check(probe->log, "zero_win32_heap",
                uc_mem_write(uc, address + offset, zeros, length))) {
                return 0;
            }
        }
    }
    GuestAllocation *allocation = malloc(sizeof(*allocation));
    if (allocation == NULL) {
        return 0;
    }
    *allocation = (GuestAllocation){.offset = offset, .size = span, .next = *link};
    *link = allocation;
    return address;
}

static bool free_win32_heap(GuestHeap *heap, const uint32_t *args)
{
    uint32_t address = args[2];
    if (args[0] != STARTUP_HEAP_HANDLE || (args[1] & ~HEAP_NO_SERIALIZE)
        || address < WIN32_HEAP_BASE) {
        return false;
    }
    uint32_t offset = address - WIN32_HEAP_BASE;
    GuestAllocation **link = &heap->allocations;
    while (*link != NULL && (*link)->offset < offset) {
        link = &(*link)->next;
    }
    GuestAllocation *allocation = *link;
    if (allocation == NULL || allocation->offset != offset) {
        return false;
    }
    *link = allocation->next;
    free(allocation);
    return true;
}

static void destroy_win32_heap(GuestHeap *heap)
{
    while (heap->allocations != NULL) {
        GuestAllocation *allocation = heap->allocations;
        heap->allocations = allocation->next;
        free(allocation);
    }
}

static bool verify_heap_page(uc_engine *uc, FILE *log, uint32_t page)
{
    uint32_t header[2];
    uint8_t marker;
    if (!check(log, "read_heap_header", uc_mem_read(uc, page, header, sizeof(header)))
        || !check(log, "read_heap_marker", uc_mem_read(uc, page + 0xf8, &marker, sizeof(marker)))) {
        return false;
    }
    fprintf(log, "heap_page=0x%08" PRIx32 " next=0x%08" PRIx32 " count=0x%02" PRIx32 " marker=0x%02x\n",
        page, header[0], header[1], (unsigned)marker);
    return header[0] == page + 8 && header[1] == 0xf0 && marker == 0xff;
}

typedef struct {
    uint32_t debug_info;
    int32_t lock_count;
    int32_t recursion_count;
    uint32_t owner;
    uint32_t semaphore;
    uint32_t spin_count;
} GuestCriticalSection;

_Static_assert(sizeof(GuestCriticalSection) == 24, "32-bit Windows critical section layout");
static const GuestCriticalSection unlocked_critical_section = {.lock_count = -1};

static bool change_critical_section(uc_engine *uc, FILE *log, uint32_t address, bool enter)
{
    GuestCriticalSection state;
    if (!check(log, "read_critical_section", uc_mem_read(uc, address, &state, sizeof(state)))) {
        return false;
    }
    // This guest has one thread. The owner and recursion count cover the startup locks.
    if (state.recursion_count < 0 || state.recursion_count == INT32_MAX
        || state.lock_count != state.recursion_count - 1
        || state.owner != (state.recursion_count == 0 ? 0 : STARTUP_THREAD_ID)
        || (!enter && state.recursion_count == 0)) {
        fputs("error=invalid_critical_section_state\n", log);
        return false;
    }
    state.recursion_count += enter ? 1 : -1;
    state.lock_count = state.recursion_count - 1;
    state.owner = state.recursion_count == 0 ? 0 : STARTUP_THREAD_ID;
    return check(log, "write_critical_section", uc_mem_write(uc, address, &state, sizeof(state)));
}

static bool in_committed_heap(const Probe *probe, uint32_t address, uint32_t size)
{
    return size <= probe->committed_size && address >= RESERVATION_BASE
        && address - RESERVATION_BASE <= probe->committed_size - size;
}

static bool verify_startup_state(uc_engine *uc, Probe *probe)
{
    FILE *log = probe->log;
    for (unsigned i = 0; i < EXPECTED_CALL_COUNT; ++i) {
        if (expected_calls[i].import == INIT_CRITICAL_SECTION && expected_calls[i].args[0] != 0) {
            GuestCriticalSection state;
            if (!check(log, "read_critical_section",
                uc_mem_read(uc, expected_calls[i].args[0], &state, sizeof(state)))
                || memcmp(&state, &unlocked_critical_section, sizeof(state)) != 0) {
                fputs("error=critical_section_state\n", log);
                return false;
            }
        }
    }
    uint32_t tls_value, record[2];
    if (probe->tls_slots_allocated != 1
        || !check(log, "read_tls_slot", uc_mem_read(uc, TEB_BASE + TEB_TLS_SLOTS, &tls_value, sizeof(tls_value)))
        || !in_committed_heap(probe, tls_value, CRT_THREAD_DATA_SIZE)
        || !check(log, "read_crt_thread_data", uc_mem_read(uc, tls_value, record, sizeof(record)))) {
        fputs("error=crt_thread_data\n", log);
        return false;
    }
    fprintf(log, "tls_slot=0 value=0x%08" PRIx32 " crt_thread_id=%" PRIu32 " crt_thread_handle=0x%08" PRIx32 "\n",
        tls_value, record[0], record[1]);
    return record[0] == STARTUP_THREAD_ID && record[1] == UINT32_MAX;
}

static bool verify_crt_io_table(uc_engine *uc, Probe *probe)
{
    FILE *log = probe->log;
    uint32_t address, count;
    uint8_t entries[CRT_IO_SIZE];
    if (!check(log, "read_crt_io_table", uc_mem_read(uc, CRT_IO_TABLE, &address, sizeof(address)))
        || !check(log, "read_crt_io_count", uc_mem_read(uc, CRT_IO_COUNT, &count, sizeof(count)))
        || address != WIN32_HEAP_BASE || count != CRT_IO_ENTRIES
        || !check(log, "read_crt_io_entries", uc_mem_read(uc, address, entries, sizeof(entries)))) {
        fputs("error=crt_io_table\n", log);
        return false;
    }
    for (unsigned i = 0; i < CRT_IO_ENTRIES; ++i) {
        const uint8_t *entry = entries + i * CRT_IO_ENTRY_SIZE;
        uint32_t handle = i < STD_HANDLE_COUNT ? STD_HANDLE_BASE + i : UINT32_MAX;
        uint8_t flags = i < STD_HANDLE_COUNT ? CRT_OPEN_TEXT_DEVICE : 0;
        if (read_le32(entry) != handle || entry[4] != flags || entry[5] != 0x0a
            || read_le32(entry + 8) != 0) {
            fprintf(log, "error=crt_io_entry index=%u\n", i);
            return false;
        }
    }
    fprintf(log, "crt_io_table=0x%08" PRIx32 " initialized_entries=%" PRIu32 " standard_handles=%u\n",
        address, count, STD_HANDLE_COUNT);
    return true;
}

static bool verify_locale(uc_engine *uc, Probe *probe, uint32_t return_address)
{
    FILE *log = probe->log;
    uint32_t codepage;
    uint8_t flags[256], case_map[256];
    GuestCriticalSection lock;
    if (return_address != 0x004a0af4
        || !check(log, "read_codepage", uc_mem_read(uc, CRT_CODEPAGE, &codepage, sizeof(codepage)))
        || !check(log, "read_character_flags", uc_mem_read(uc, CRT_CHAR_FLAGS, flags, sizeof(flags)))
        || !check(log, "read_case_map", uc_mem_read(uc, CRT_CASE_MAP, case_map, sizeof(case_map)))
        || !check(log, "read_locale_lock", uc_mem_read(uc, probe->locale_lock, &lock, sizeof(lock)))) {
        fputs("error=locale_state\n", log);
        return false;
    }
    fprintf(log, "crt_codepage=%" PRIu32 " ascii_case=%02x/%02x extended_case=%02x/%02x\n",
        codepage, case_map['A'], case_map['a'], case_map[0xc9], case_map[0xe9]);
    bool valid = codepage == WIN32_ANSI_CODEPAGE
        && (flags['A'] & 0x10) && (flags['a'] & 0x20)
        && (flags[0xc9] & 0x10) && (flags[0xe9] & 0x20)
        && case_map['A'] == 'a' && case_map['a'] == 'A'
        && case_map[0xc9] == 0xe9 && case_map[0xe9] == 0xc9
        && case_map[0x8a] == 0x9a && case_map[0x9a] == 0x8a
        && (flags['0'] & 0x30) == 0
        && memcmp(&lock, &unlocked_critical_section, sizeof(lock)) == 0;
    if (!valid) {
        fputs("error=unexpected_crt_locale_tables\n", log);
    }
    return valid;
}

static bool guest_string_is(uc_engine *uc, uint32_t address, const char *expected)
{
    char buffer[64];
    size_t bytes = strlen(expected) + 1;
    return address != 0 && bytes <= sizeof(buffer)
        && uc_mem_read(uc, address, buffer, bytes) == UC_ERR_OK
        && memcmp(buffer, expected, bytes) == 0;
}

static uint32_t write_module_filename(uc_engine *uc, Probe *probe, const uint32_t *args)
{
    if ((args[0] != 0 && args[0] != IMAGE_BASE) || args[1] == 0 || args[2] == 0) {
        return 0;
    }
    char path[sizeof(guest_module_path)];
    size_t bytes = args[2] < sizeof(path) ? args[2] : sizeof(path);
    memcpy(path, guest_module_path, bytes - 1);
    path[bytes - 1] = '\0';
    if (!check(probe->log, "write_module_filename", uc_mem_write(uc, args[1], path, bytes))) {
        return 0;
    }
    return args[2] < sizeof(path) ? (uint32_t)bytes : (uint32_t)bytes - 1;
}

static bool verify_win_main(uc_engine *uc, Probe *probe)
{
    FILE *log = probe->log;
    uint32_t sp, frame[5], argc, argv, vector[3], envp, first_environment;
    uint16_t fpcw;
    const uint32_t command_tail = COMMAND_LINE_BASE + sizeof(guest_command_line) - sizeof(GUEST_START_OPTION);
    if (!check(log, "win_main_esp", uc_reg_read(uc, UC_X86_REG_ESP, &sp))
        || !check(log, "win_main_args", uc_mem_read(uc, sp, frame, sizeof(frame)))
        || !check(log, "win_main_fpcw", uc_reg_read(uc, UC_X86_REG_FPCW, &fpcw))
        || !check(log, "read_argc", uc_mem_read(uc, CRT_ARGC, &argc, sizeof(argc)))
        || !check(log, "read_argv", uc_mem_read(uc, CRT_ARGV, &argv, sizeof(argv)))
        || !check(log, "read_argv_entries", uc_mem_read(uc, argv, vector, sizeof(vector)))
        || !check(log, "read_envp", uc_mem_read(uc, CRT_ENVP, &envp, sizeof(envp)))
        || !check(log, "read_envp_entry", uc_mem_read(uc, envp, &first_environment, sizeof(first_environment)))) {
        return false;
    }
    fprintf(log, "win_main=0x%08x return=0x%08" PRIx32 " instance=0x%08" PRIx32
        " previous_instance=0x%08" PRIx32 " command_tail=0x%08" PRIx32 " show=%" PRIu32
        " fpcw=0x%04x argc=%" PRIu32 "\n",
        WIN_MAIN, frame[0], frame[1], frame[2], frame[3], frame[4], (unsigned)fpcw, argc);
    bool valid = probe->command_line_read && probe->environment == 0
        && frame[0] == 0x004a0bb2 && frame[1] == IMAGE_BASE && frame[2] == 0
        && frame[3] == command_tail && frame[4] == 10 && fpcw == 0x0200
        && argc == 2 && vector[2] == 0 && first_environment == 0
        && guest_string_is(uc, vector[0], guest_module_path)
        && guest_string_is(uc, vector[1], guest_start_option())
        && guest_string_is(uc, CRT_MODULE_PATH, guest_module_path);
    if (!valid) {
        fputs("error=unexpected_win_main_state\n", log);
    }
    return valid;
}

static uint32_t guest_time_milliseconds(void)
{
#if VITA_GOG_RACE_PLAY
    uint32_t replay;
    if (race_drive_replay_clock(&replay)) return replay;
#endif
    return (uint32_t)(sceKernelGetProcessTimeWide() / 1000);
}

static void note_guest_timer_call(Probe *probe)
{
    ++probe->reached;
    if (probe->timer_calls++ == 0) fputs("timer=timeGetTime\n", probe->log);
}

#if VITA_GOG_RACE_PLAY
static bool console_output_handle(uint32_t handle)
{
    return handle == STD_HANDLE_BASE + 1 || handle == STD_HANDLE_BASE + 2;
}

static uint32_t write_guest_console(uc_engine *uc, FILE *log, const uint32_t *args, uint32_t *error)
{
    const bool output = console_output_handle(args[0]);
    const uint32_t requested = args[2];
    uint32_t written = 0;
    char data[512];
    *error = output ? WIN32_ERROR_INVALID_PARAMETER : 6;
    if (args[4] || (!args[1] && requested) || requested > UINT32_MAX - args[1]) return 0;
    const uint32_t length = output || requested < sizeof(data) ? requested : sizeof(data);
    while (written < length) {
        const size_t count = length - written < sizeof(data) ? length - written : sizeof(data);
        if (uc_mem_read(uc, args[1] + written, data, count) != UC_ERR_OK) return 0;
        if (!written) fputs("guest_console=", log);
        if (fwrite(data, 1, count, log) != count) return 0;
        written += count;
    }
    if (written && data[(written - 1) % sizeof(data)] != '\n') fputc('\n', log);
    if (!output) return 0;
    if (args[3] && uc_mem_write(uc, args[3], &written, sizeof(written)) != UC_ERR_OK) return 0;
    *error = 0;
    return 1;
}
#endif

#if VITA_GOG_RACE_PLAY
static void publish_sound_draw_prefix(Probe *probe)
{
    if (probe->audio_draw_began && sceKernelGetSystemTimeWide() - probe->audio_draw_began >= 8000
        && render_thread_sound_prefix()) {
        ++probe->audio_draw_published;
        probe->audio_draw_began = 0;
    }
}
#endif

#if VITA_GOG_RACE_PLAY
// 10.27: plays a film of the game. The game's own callback is left out: it would copy every picture in the emulator. False for the
// three films before the main menu; only a planet's film leads into a race.
static bool play_movie(uc_engine *uc, Probe *probe, uint32_t guest_path)
{
    // Accept, cancel and menu accept of the last picture, and the first player's race buttons: the callback clears them too.
    enum { ACCEPT_PRESSED = 0x004d6b40, RACE_BUTTONS = 0x00e98eb0 };
    char path[260] = {0};
    for (unsigned i = 0; i + 1 < sizeof(path) && uc_mem_read(uc, guest_path + i, path + i, 1) == UC_ERR_OK && path[i]; ++i) {}
    const char *name = path;
    for (const char *c = path; *c; ++c) {
        if (*c == '\\' || *c == '/') name = c + 1;
    }
    const MovieStartFilm start = movie_start_take(name);  // already played while the game was loading?
    bool shown = start != MOVIE_START_UNKNOWN;  // beside the loading, even if none was seen: presses from that time are dropped too
    if (!shown) {
        const uint64_t began = sceKernelGetProcessTimeWide();
        shown = movie_player_play(&probe->graphics, probe->log, probe->files.root, name);
        probe->films_us += sceKernelGetProcessTimeWide() - began;
    }
    if (shown) {
        static const uint32_t none[3];
        uc_mem_write(uc, ACCEPT_PRESSED, none, sizeof(none));
        uc_mem_write(uc, RACE_BUTTONS, none, sizeof(none[0]));
        win32_input_drop_presses(&probe->input);
    }
    return strncasecmp(name, "Planet", 6) == 0;
}
#endif

static bool run_import(uc_engine *uc, Probe *probe, unsigned id, const uint32_t *args)
{
    FILE *log = probe->log;
    uint32_t result = imports[id].result;
    if (nls_exports[id] != NULL) {
        result = nls_exports[id](uc, args);
        fprintf(log, "nls_result=%" PRIu32 "\n", result);
        return result != 0 && check(log, "import_result", uc_reg_write(uc, UC_X86_REG_EAX, &result));
    }
    if (system_exports[id].file != 0) {
#if VITA_GOG_RACE_PLAY
        if (probe->audio_draw_began) publish_sound_draw_prefix(probe);
        const uint64_t file_start = (probe->input.race_active || probe->input.drive_override)
            && (id == CREATE_FILE || id == READ_FILE) && render_thread_trace_scene()
            ? sceKernelGetSystemTimeWide() : 0;
        const char *wav = id == READ_FILE ? win32_file_wav_path(&probe->files, args[0]) : NULL;
        if (id == READ_FILE) win32_audio_read_wav(wav);
        if (id == CLOSE_HANDLE && win32_audio_close_handle(args[0])) {
            result = 1;
            return check(log, "audio_close_handle", uc_reg_write(uc, UC_X86_REG_EAX, &result));
        }
#endif
        uint32_t error;
        result = win32_file_call(uc, &probe->files, log, system_exports[id].file, args, &error);
#if VITA_GOG_RACE_PLAY
        if (file_start) {
            const uint64_t end = sceKernelGetSystemTimeWide();
            if (end - file_start >= 2000) {
                fprintf(log, "race_file_wait frame=%u operation=%s begin_us=%" PRIu64 " end_us=%" PRIu64
                    " bytes=%" PRIu32 " error=%" PRIu32 " wav=%u\n", render_thread_last_frame() + 1,
                    id == CREATE_FILE ? "open" : "read", file_start, end, id == READ_FILE ? args[2] : 0,
                    error, wav != NULL);
            }
        }
        if (probe->audio_draw_began) publish_sound_draw_prefix(probe);
        if (session_profile) {
            SessionImport *event = &session_samples[session_sample].imports[id];
            event->file_status += error != 0;
            if (id == READ_FILE || id == WRITE_FILE) event->requested_bytes += args[2];
        }
#endif
        if (probe->log_import || error != 0) {
            fprintf(log, "file_result=0x%08" PRIx32 " last_error=%" PRIu32 "\n", result, error);
        }
        return (error == 0 && id != SET_FILE_POINTER
            ? true : check(log, "write_file_error", uc_mem_write(uc, TEB_BASE + TEB_LAST_ERROR, &error, sizeof(error))))
            && check(log, "file_import_result", uc_reg_write(uc, UC_X86_REG_EAX, &result));
    }
    if (system_exports[id].registry != 0) {
        result = win32_registry_call(uc, &probe->registry, system_exports[id].registry, args);
        fprintf(log, "registry_result=%" PRIu32 "\n", result);
        return check(log, "registry_import_result", uc_reg_write(uc, UC_X86_REG_EAX, &result));
    }
    if (system_exports[id].version != 0) {
        result = win32_version_call(uc, &probe->version, system_exports[id].version, args);
        fprintf(log, "version_result=%" PRIu32 "\n", result);
        return check(log, "version_import_result", uc_reg_write(uc, UC_X86_REG_EAX, &result));
    }
    switch (id) {
    case HEAP_CREATE:
        result = create_win32_heap(uc, probe, args);
        if (result == 0) {
            return false;
        }
        break;
    case VIRTUAL_ALLOC:
        result = virtual_alloc(uc, probe, args);
#if VITA_GOG_RACE_PLAY
        if (session_profile) session_samples[session_sample].imports[id].requested_bytes += args[1];
#endif
        fprintf(log, "virtual_alloc_result=0x%08" PRIx32
            " reserved=0x%08" PRIx32 " committed=0x%08" PRIx32 "\n",
            result, probe->reserved_size, probe->committed_size);
        if (result == 0) {
            return false;
        }
        break;
    case INIT_CRITICAL_SECTION:
        return check(log, "initialize_critical_section", uc_mem_write(uc, args[0],
            &unlocked_critical_section, sizeof(unlocked_critical_section)));
    case ENTER_CRITICAL_SECTION:
    case LEAVE_CRITICAL_SECTION:
        return change_critical_section(uc, log, args[0], id == ENTER_CRITICAL_SECTION);
    case INTERLOCKED_INCREMENT:
    case INTERLOCKED_DECREMENT:
        // The compatibility layer executes one guest thread at a time.
        if (!check(log, "read_interlocked_value", uc_mem_read(uc, args[0], &result, sizeof(result)))) {
            return false;
        }
        result = id == INTERLOCKED_INCREMENT ? result + 1 : result - 1;
        if (!check(log, "write_interlocked_value", uc_mem_write(uc, args[0], &result, sizeof(result)))) {
            return false;
        }
        break;
    case TLS_ALLOC:
        result = probe->tls_slots_allocated == TLS_SLOT_COUNT ? UINT32_MAX : probe->tls_slots_allocated++;
        break;
    case TLS_SET_VALUE:
        if (args[0] >= probe->tls_slots_allocated) {
            result = 0;
            break;
        }
        if (!check(log, "write_tls_slot",
            uc_mem_write(uc, TEB_BASE + TEB_TLS_SLOTS + 4 * args[0], &args[1], sizeof(args[1])))) {
            return false;
        }
        result = 1;
        break;
    case HEAP_ALLOC:
        result = allocate_win32_heap(uc, probe, args);
        if (probe->log_import || result == 0) {
            fprintf(log, "heap_alloc_result=0x%08" PRIx32 " bytes=0x%08" PRIx32 "\n", result, args[2]);
        }
        if (result == 0) {
            return false;
        }
        break;
    case HEAP_FREE:
        result = free_win32_heap(&probe->win32_heap, args);
        if (probe->log_import || result == 0) {
            fprintf(log, "heap_free_result=%" PRIu32 "\n", result);
        }
        if (result == 0) {
            return false;
        }
        break;
    case GET_STARTUP_INFO:
        // A local process launch with no inherited handles or startup overrides.
        return args[0] >= STACK_BASE && args[0] <= STACK_BASE + STACK_SIZE - STARTUPINFOA_SIZE
            && check(log, "write_startup_info",
            uc_mem_write(uc, args[0], (const uint8_t[STARTUPINFOA_SIZE]){STARTUPINFOA_SIZE}, STARTUPINFOA_SIZE));
    case GET_STD_HANDLE:
        result = args[0] >= (uint32_t)STD_ERROR_HANDLE && args[0] <= (uint32_t)STD_INPUT_HANDLE
            ? STD_HANDLE_BASE + ((uint32_t)STD_INPUT_HANDLE - args[0]) : UINT32_MAX;
        break;
    case GET_FILE_TYPE:
        if (win32_is_file_handle(&probe->files, args[0])) {
            result = FILE_TYPE_DISK;
        } else if (args[0] >= STD_HANDLE_BASE && args[0] < STD_HANDLE_BASE + STD_HANDLE_COUNT) {
            result = FILE_TYPE_CHAR;
        }
        break;
    case SET_HANDLE_COUNT:
        result = args[0];
        break;
    case GET_ACP:
        if (!probe->inside_win_main && !verify_crt_io_table(uc, probe)) {
            return false;
        }
        break;
    case GET_ENVIRONMENT: {
        // An empty UTF-16 environment block has two terminating nulls.
        const uint32_t allocation[] = {STARTUP_HEAP_HANDLE, HEAP_ZERO_MEMORY, 4};
        if (probe->environment != 0) {
            return false;
        }
        result = allocate_win32_heap(uc, probe, allocation);
        probe->environment = result;
        if (result == 0) {
            return false;
        }
        break;
    }
    case FREE_ENVIRONMENT: {
        const uint32_t allocation[] = {STARTUP_HEAP_HANDLE, 0, args[0]};
        if (args[0] != probe->environment || !free_win32_heap(&probe->win32_heap, allocation)) {
            return false;
        }
        probe->environment = 0;
        result = 1;
        break;
    }
    case GET_MODULE_FILENAME:
        result = write_module_filename(uc, probe, args);
        if (result == 0) {
            return false;
        }
        break;
    case GET_MODULE_HANDLE:
        if (args[0] == 0 || guest_string_is(uc, args[0], guest_module_path)) {
            result = IMAGE_BASE;
        } else if (guest_string_is(uc, args[0], "KERNEL32")
            || guest_string_is(uc, args[0], "KERNEL32.dll")) {
            result = KERNEL32_HANDLE;
        }
        break;
    case GET_PROC_ADDRESS:
        if (args[0] == KERNEL32_HANDLE && guest_string_is(uc, args[1], "IsProcessorFeaturePresent")) {
            result = import_address(IS_PROCESSOR_FEATURE_PRESENT);
        }
        break;
    case GET_LAST_ERROR:
        if (!check(log, "read_last_error", uc_mem_read(uc, TEB_BASE + TEB_LAST_ERROR, &result, sizeof(result)))) {
            return false;
        }
        break;
    case SET_LAST_ERROR:
        return check(log, "set_last_error", uc_mem_write(uc, TEB_BASE + TEB_LAST_ERROR, &args[0], sizeof(args[0])));
    case TLS_GET_VALUE: {
        uint32_t error = WIN32_ERROR_INVALID_PARAMETER;
        if (args[0] < probe->tls_slots_allocated) {
            error = 0;
            if (!check(log, "tls_get_value",
                uc_mem_read(uc, TEB_BASE + TEB_TLS_SLOTS + 4 * args[0], &result, sizeof(result)))) {
                return false;
            }
        }
        if (!check(log, "tls_get_last_error", uc_mem_write(uc, TEB_BASE + TEB_LAST_ERROR, &error, sizeof(error)))) {
            return false;
        }
        fprintf(log, "tls_get_result=0x%08" PRIx32 "\n", result);
        break;
    }
    case TIME_GET_TIME:
        result = guest_time_milliseconds();
        break;
#if VITA_GOG_RACE_PLAY
    case SET_CONSOLE_TEXT_ATTRIBUTE:
        // The guest console maps to the Vita report, which has no color state.
        result = console_output_handle(args[0]);
        if (!result) {
            const uint32_t invalid_handle = 6;
            if (!check(log, "console_last_error",
                uc_mem_write(uc, TEB_BASE + TEB_LAST_ERROR, &invalid_handle, sizeof(invalid_handle)))) return false;
        }
        break;
    case WRITE_CONSOLE: {
        uint32_t error;
        result = write_guest_console(uc, log, args, &error);
        if (error && !check(log, "console_last_error",
            uc_mem_write(uc, TEB_BASE + TEB_LAST_ERROR, &error, sizeof(error)))) return false;
        break;
    }
    case CREATE_EVENT: result = win32_audio_create_event(args); break;
    case SET_EVENT: result = win32_audio_event_handle(args[0]); break;
    case CREATE_THREAD: result = win32_audio_create_thread(uc, args); break;
    case TERMINATE_THREAD: result = win32_audio_thread_handle(args[0]); break;
    case DELETE_CRITICAL_SECTION: break;
#endif
    case CO_INITIALIZE:
        if (args[0] != 0 || probe->com_initializations == UINT32_MAX) {
            result = UINT32_C(0x80070057); // E_INVALIDARG
        } else {
            result = probe->com_initializations++ == 0 ? 0 : 1; // S_OK or S_FALSE
        }
        break;
    case CO_UNINITIALIZE:
        if (probe->com_initializations != 0) {
            --probe->com_initializations;
        }
        break;
    case CO_CREATE_INSTANCE: {
        uint8_t clsid[16], iid[16];
        uint32_t empty = 0;
        if (args[4] == 0 || uc_mem_write(uc, args[4], &empty, sizeof(empty)) != UC_ERR_OK
            || args[0] == 0 || uc_mem_read(uc, args[0], clsid, sizeof(clsid)) != UC_ERR_OK
            || args[3] == 0 || uc_mem_read(uc, args[3], iid, sizeof(iid)) != UC_ERR_OK) {
            result = UINT32_C(0x80070057);
        } else {
            result = probe->com_initializations == 0 ? UINT32_C(0x800401f0) : UINT32_C(0x80040154);
#if VITA_GOG_RACE_PLAY
            if (probe->com_initializations && args[1] == 0 && (args[2] & 1)
                && win32_audio_create(uc, clsid, iid, args[4])) {
                result = 0;
            }
#endif
        }
        fprintf(log, "com_class_result=0x%08" PRIx32 "\n", result);
        break;
    }
    case DIRECT_INPUT_CREATE:
        result = win32_input_create(uc, &probe->input, args);
        fprintf(log, "directinput_result=0x%08" PRIx32 "\n", result);
        break;
    case GET_COMPUTER_NAME: {
        static const char name[] = "PSVITA";
        uint32_t capacity;
        if (args[1] == 0 || uc_mem_read(uc, args[1], &capacity, sizeof(capacity)) != UC_ERR_OK) {
            break;
        }
        bool enough = args[0] != 0 && capacity >= sizeof(name);
        uint32_t size = enough ? sizeof(name) - 1 : sizeof(name);
        if (!check(log, "computer_name_size", uc_mem_write(uc, args[1], &size, sizeof(size)))) {
            return false;
        }
        if (enough) {
            result = uc_mem_write(uc, args[0], name, sizeof(name)) == UC_ERR_OK;
        } else {
            const uint32_t error = 111; // ERROR_BUFFER_OVERFLOW
            if (!check(log, "computer_name_error", uc_mem_write(uc, TEB_BASE + TEB_LAST_ERROR, &error, sizeof(error)))) {
                return false;
            }
        }
        break;
    }
    case FORMAT_VERSION_QUERY: {
        static const char version_format[] = "\\StringFileInfo\\%04X%04X\\FileVersion";
        char query[64];
        if (!guest_string_is(uc, args[1], version_format)) {
            fputs("error=unsupported_wsprintf_format\n", log);
            return false;
        }
        int length = snprintf(query, sizeof(query), version_format,
            (unsigned)(args[2] & 0xffff), (unsigned)(args[3] & 0xffff));
        if (length < 0 || (size_t)length >= sizeof(query)
            || !check(log, "write_version_query", uc_mem_write(uc, args[0], query, (size_t)length + 1))) {
            return false;
        }
        result = (uint32_t)length;
        break;
    }
    case SMUSH_SET_VOLUME:
#if VITA_GOG_RACE_PLAY
        movie_player_volume(args[0]);
#endif
        break;
    case SMUSH_PLAY:
        // The original caller goes on in any case and does not look at the result.
#if VITA_GOG_RACE_PLAY
        if (!play_movie(uc, probe, args[0])) {
            fflush(log);
            break;
        }
#else
        fputs("movie_skipped=smush_playback_unavailable\n", log);
#endif
#if !VITA_GOG_BUDGET_PROFILE
        start_guest_pc_profile(log, probe->guest_started);
#endif
#ifdef VITA_GOG_MATRIX_RECOMP
        matrix_recomp_race_start();
#endif
#if VITA_GOG_CLIP_RACE_REPLAY
        clip_race_replay_start();
#endif
#if VITA_GOG_CLIP_LIVE
        clip_live_race_start();
#endif
#if VITA_GOG_RACE_DRIVE
        race_drive_start(probe->guest_started);
#endif
#if VITA_GOG_FACE_PACK
        face_pack_race_start();
#endif
#if VITA_GOG_MODEL_COLOR
        model_color_race_start();
#endif
#if VITA_GOG_CAMERA_PROJECTION
        camera_projection_race_start();
#endif
#if VITA_GOG_FACE_GEOMETRY
        face_geometry_race_start();
#endif
#if VITA_GOG_MESH_TRANSFORM
        mesh_transform_race_start();
#endif
#if VITA_GOG_COLLISION_LIVE
        if (!probe->original_vehicle_session) collision_live_race_start();
#endif
#if VITA_GOG_WORLD_CULL
        world_cull_race_start();
#endif
#if VITA_GOG_MESH_FACE_BATCH
        mesh_face_batch_race_start();
#endif
        fflush(log);
        break;
    }
    return check(log, "import_result", uc_reg_write(uc, UC_X86_REG_EAX, &result));
}

static bool pending_guest_call(const Probe *probe)
{
    return probe->window_continuation.kind != WIN32_WINDOW_NO_CALLBACK
        || probe->window_continuation.generic.address != 0;
}

static void schedule_guest_call(Probe *probe, Win32GuestCallback callback, uint32_t resume_pc,
    uint32_t resume_sp, uint32_t result)
{
    probe->window_continuation = (WindowContinuation){
        .generic = callback, .guest_pc = resume_pc, .guest_sp = resume_sp, .result = result,
    };
}

static bool trace_import(unsigned id, unsigned calls)
{
    switch (id) {
    case ENTER_CRITICAL_SECTION:
    case LEAVE_CRITICAL_SECTION:
    case HEAP_ALLOC:
    case HEAP_FREE:
    case GET_FILE_TYPE:
    case READ_FILE:
    case SET_FILE_POINTER:
    case CLOSE_HANDLE:
    case GET_KEY_NAME:
    case PEEK_MESSAGE:
    case GET_CURSOR_POS:
        return calls < 9;
    default:
        return true;
    }
}

static bool inspect_import(uc_engine *uc, Probe *probe, uint64_t address)
{
    unsigned index = probe->reached;
    uint64_t offset = address - IMPORT_BASE;
    unsigned id = (unsigned)(offset / IMPORT_STRIDE);
    if ((!probe->inside_win_main && index >= MAX_STARTUP_IMPORTS) || offset >= IMPORT_COUNT * IMPORT_STRIDE
        || (offset % IMPORT_STRIDE) != 0
        || (index < EXPECTED_CALL_COUNT && id != expected_calls[index].import)) {
        fprintf(probe->log, "error=unexpected_import address=0x%08" PRIx64 "\n", address);
        return false;
    }
    const Win32Import *import = &imports[id];
    if (probe->inside_win_main && id == TIME_GET_TIME) {
        note_guest_timer_call(probe);
        return run_import(uc, probe, id, NULL);
    }
    uint32_t sp;
    uint32_t frame[1 + MAX_IMPORT_ARGS];
    size_t frame_size = sizeof(frame[0]) * (1 + import->arg_count);
    if (!check(probe->log, "import_esp", uc_reg_read(uc, UC_X86_REG_ESP, &sp))
        || sp < STACK_BASE || sp > STACK_BASE + STACK_SIZE - frame_size
        || !check(probe->log, "import_frame", uc_mem_read(uc, sp, frame, frame_size))) {
        fprintf(probe->log, "error=invalid_import_frame name=%s\n", import->name);
        return false;
    }
    probe->log_import = !probe->inside_win_main || trace_import(id, ++probe->import_calls[id]);
    if (probe->log_import) {
        fprintf(probe->log, "%s return=0x%08" PRIx32, import->name, frame[0]);
        for (unsigned i = 0; i < import->arg_count; ++i) {
            fprintf(probe->log, " arg%u=0x%08" PRIx32, i, frame[i + 1]);
        }
    }
    if (probe->inside_win_main) {
        if (probe->log_import) {
            fputc('\n', probe->log);
        }
        ++probe->reached;
        if (id == DIRECT_DRAW_ENUMERATE || id == DIRECT_DRAW_CREATE) {
            uint32_t result;
            Win32GuestCallback callback = {0};
            probe->draw.attached_window = probe->window.handle;
            if (id == DIRECT_DRAW_ENUMERATE) {
                result = win32_draw_enumerate(uc, frame + 1, &callback);
            } else {
                result = win32_draw_create(uc, &probe->draw, frame + 1);
            }
            fprintf(probe->log, "directdraw_result=0x%08" PRIx32 "\n", result);
            if (callback.address != 0) {
                schedule_guest_call(probe, callback, frame[0], sp + frame_size, result);
                return true;
            }
            return check(probe->log, "directdraw_import_result", uc_reg_write(uc, UC_X86_REG_EAX, &result));
        }
        if (window_exports[id].call != 0) {
            uint32_t result;
            Win32WindowCallback callback;
            if (!win32_window_call(uc, &probe->window, window_exports[id].call, frame + 1, &result, &callback)) {
                return false;
            }
            if (probe->log_import) {
                fprintf(probe->log, "window_result=0x%08" PRIx32 "\n", result);
            }
            if (callback != WIN32_WINDOW_NO_CALLBACK) {
                probe->window_continuation = (WindowContinuation){
                    .kind = callback, .guest_pc = frame[0], .guest_sp = sp + frame_size, .result = result,
                };
                return true;
            }
            return check(probe->log, "window_import_result", uc_reg_write(uc, UC_X86_REG_EAX, &result));
        }
        return run_import(uc, probe, id, frame + 1);
    }
    if (index >= EXPECTED_CALL_COUNT) {
        fputc('\n', probe->log);
        ++probe->reached;
        if (id == GET_COMMAND_LINE && !probe->command_line_read) {
            if (!verify_locale(uc, probe, frame[0])) {
                return false;
            }
            probe->command_line_read = true;
        }
        if (nls_exports[id] != NULL || id == ENTER_CRITICAL_SECTION || id == LEAVE_CRITICAL_SECTION
            || id == HEAP_ALLOC || id == HEAP_FREE || id == GET_STARTUP_INFO
            || (id >= GET_COMMAND_LINE && id <= IS_PROCESSOR_FEATURE_PRESENT)) {
            return run_import(uc, probe, id, frame + 1);
        }
        fprintf(probe->log, "error=unexpected_startup_import name=%s\n", import->name);
        return false;
    }
    bool matches = frame[0] == expected_calls[index].return_address;
    for (unsigned i = 0; i < import->arg_count; ++i) {
        uint32_t value = frame[i + 1];
        bool arg_matches = value == expected_calls[index].args[i];
        if (id == TLS_SET_VALUE && i == 1) {
            arg_matches = in_committed_heap(probe, value, CRT_THREAD_DATA_SIZE);
        }
        if (id == GET_STARTUP_INFO) {
            arg_matches = value == sp + 0x1c && value <= STACK_BASE + STACK_SIZE - STARTUPINFOA_SIZE;
        }
        if (id == INIT_CRITICAL_SECTION && expected_calls[index].args[0] == 0) {
            arg_matches = in_committed_heap(probe, value, sizeof(GuestCriticalSection));
            probe->locale_lock = value;
        }
        if (id == ENTER_CRITICAL_SECTION && expected_calls[index].args[0] == 0) {
            arg_matches = probe->locale_lock != 0 && value == probe->locale_lock;
        }
        matches = matches && arg_matches;
    }
    if (id == GET_VERSION) {
        uint32_t fs_head;
        if (!check(probe->log, "read_teb", uc_mem_read(uc, TEB_BASE, &fs_head, sizeof(fs_head)))) {
            return false;
        }
        fprintf(probe->log, " fs_head=0x%08" PRIx32, fs_head);
        matches = matches && fs_head == STACK_TOP - 0x18;
    }
    fputc('\n', probe->log);
    if (!matches) {
        fprintf(probe->log, "error=unexpected_import_frame name=%s\n", import->name);
        return false;
    }
    // Check the heap before the guest allocates its thread data.
    if (id == TLS_ALLOC && (probe->committed_size != 0x10000
        || !verify_heap_page(uc, probe->log, RESERVATION_BASE)
        || !verify_heap_page(uc, probe->log, RESERVATION_BASE + probe->committed_size - PAGE_SIZE))) {
        fputs("error=heap_page_contents\n", probe->log);
        return false;
    }
    if (id == GET_STARTUP_INFO && !verify_startup_state(uc, probe)) {
        return false;
    }
    if (!run_import(uc, probe, id, frame + 1)) {
        return false;
    }
    ++probe->reached;
    return true;
}

static void sample_guest_activity(uc_engine *uc, Probe *probe);

static void on_import_body(uc_engine *uc, uint64_t address, uint32_t size, void *data)
{
    (void)size;
    Probe *probe = data;
    uint64_t started = sceKernelGetProcessTimeWide();
#if VITA_GOG_BUDGET_PROFILE
    guest_pc_profile_set_domain(PROFILE_WIN32);
#endif
#if VITA_GOG_RACE_PLAY
    const uint64_t import_offset = address - IMPORT_BASE;
    const unsigned import_id = import_offset < IMPORT_COUNT * IMPORT_STRIDE ? (unsigned)(import_offset / IMPORT_STRIDE) : 0xffff;
    race_tick_outside_enter(RACE_OUTSIDE_IMPORT | (import_id & 0xffff), import_id < IMPORT_COUNT ? imports[import_id].name : NULL);
#endif
    probe->mismatch = !inspect_import(uc, probe, address);
#if VITA_GOG_RACE_PLAY
    race_tick_outside_phase(RACE_OUTSIDE_HOST);
#endif
#if VITA_GOG_BUDGET_PROFILE
    guest_pc_profile_set_domain(PROFILE_GUEST);
#endif
    const uint64_t elapsed = sceKernelGetProcessTimeWide() - started;
    probe->win32_host_us += elapsed;
#if VITA_GOG_RACE_PLAY
    const uint64_t offset = address - IMPORT_BASE;
    if (session_profile && offset < IMPORT_COUNT * IMPORT_STRIDE && offset % IMPORT_STRIDE == 0) {
        SessionImport *event = &session_samples[session_sample].imports[offset / IMPORT_STRIDE];
        ++event->calls;
        event->elapsed_us += elapsed;
        event->failed += probe->mismatch;
        if (elapsed > event->max_us) event->max_us = elapsed;
    }
    if (elapsed >= 4000 && probe->input.drive_override && race_drive_benchmark_list_memory()) {
        fprintf(probe->log, "race_import_slow address=%08" PRIx64 " elapsed_us=%" PRIu64 "\n", address, elapsed);
    }
#endif
#if VITA_GOG_RACE_PLAY
    // The start films ran beside the loading and are over: the loading bar comes back.
    if (movie_start_poll() && win32_draw_show_primary(&probe->draw)) movie_start_repainted();
#endif
    if (probe->mismatch || pending_guest_call(probe)) {
        check(probe->log, "stop", uc_emu_stop(uc));
    } else if (probe->guest_started != 0 && probe->callback_depth == 0 && (++probe->progress_calls & 63) == 0) {
        sample_guest_activity(uc, probe);
    }
}

static bool record_missing_call(uc_engine *uc, Probe *probe, uint64_t address)
{
    FILE *log = probe->log;
    uint32_t sp, return_address;
    if (check(log, "read_missing_call_esp", uc_reg_read(uc, UC_X86_REG_ESP, &sp))
        && sp >= STACK_BASE && sp <= STACK_BASE + STACK_SIZE - sizeof(return_address)
        && check(log, "read_missing_call_return", uc_mem_read(uc, sp, &return_address, sizeof(return_address)))
        && return_address >= IMAGE_BASE && return_address < IMAGE_BASE + IMAGE_SIZE) {
        fprintf(log, "unimplemented_import_return=0x%08" PRIx32 "\n", return_address);
        if (probe->inside_win_main) {
            probe->stopped_import = (uint32_t)address;
        }
    }
    return check(log, "stop_at_missing_call", uc_emu_stop(uc)) && probe->stopped_import != 0;
}

static bool complete_menu_exit(uc_engine *uc, Probe *probe)
{
    enum { CRT_EXIT_RETURN = 0x0049eb2e, CRT_EXIT_WRAPPER_RETURN = 0x0049ea4e,
        MAIN_MENU_QUIT_RETURN = 0x0040131d, RACE_MENU_QUIT_RETURN = 0x0042ac2c,
        GAME_STARTED = 0x0050b5a0 };
    uint32_t sp, frame[11], game_started;
    if (!probe->inside_win_main || probe->mismatch
        || uc_reg_read(uc, UC_X86_REG_ESP, &sp) != UC_ERR_OK
        || sp < STACK_BASE || sp > STACK_BASE + STACK_SIZE - sizeof(frame)
        || uc_mem_read(uc, sp, frame, sizeof(frame)) != UC_ERR_OK
        || frame[0] != CRT_EXIT_RETURN || frame[1] != 0 || frame[5] != CRT_EXIT_WRAPPER_RETURN
        || frame[6] || frame[7] || frame[8] || frame[10]
        || (frame[9] != MAIN_MENU_QUIT_RETURN && frame[9] != RACE_MENU_QUIT_RETURN)
        || uc_mem_read(uc, GAME_STARTED, &game_started, sizeof(game_started)) != UC_ERR_OK || game_started
        || probe->input.acquired || probe->input.joystick_acquired) return false;

    probe->guest_menu_exited = check(probe->log, "stop_at_guest_exit", uc_emu_stop(uc));
#if VITA_GOG_RACE_TICK
    if (probe->guest_menu_exited) race_tick_note_menu_exit();
#endif
    if (probe->guest_menu_exited) {
#if VITA_GOG_RACE_PLAY
        race_report_guest_exit();
#endif
        fprintf(probe->log, "guest_exit=menu code=0 caller=%08" PRIx32 "\n", frame[9]);
    }
    return probe->guest_menu_exited;
}

static void on_unimplemented_import(uc_engine *uc, uint64_t address, uint32_t size, void *data)
{
    (void)size;
    Probe *probe = data;
    uint32_t index = (uint32_t)(address - UNIMPLEMENTED_IMPORT_BASE);
    const UnimplementedImport *entry = &probe->unimplemented->entries[index];
    FILE *log = probe->log;
    if (entry->iat_address == 0x004ac194) {
        if (!complete_menu_exit(uc, probe)) {
            uint32_t stack = 0, frame[11] = {0};
            if (uc_reg_read(uc, UC_X86_REG_ESP, &stack) == UC_ERR_OK
                && stack >= STACK_BASE && stack <= STACK_BASE + STACK_SIZE - sizeof(frame))
                uc_mem_read(uc, stack, frame, sizeof(frame));
            fprintf(log, "error=unexpected_exit_process crt=%08" PRIx32 " wrapper=%08" PRIx32
                " caller=%08" PRIx32 " code=%" PRIu32 " input=%u joystick=%u\n",
                frame[0], frame[5], frame[9], frame[1], probe->input.acquired, probe->input.joystick_acquired);
            probe->mismatch = true;
            uc_emu_stop(uc);
        }
        return;
    }
    fprintf(log, "unimplemented_import=%.*s!", (int)entry->dll_length, entry->dll_name);
    if (entry->name != NULL) {
        fprintf(log, "%.*s", (int)entry->name_length, entry->name);
    } else {
        fprintf(log, "#%u", (unsigned)entry->ordinal);
    }
    fprintf(log, " iat=0x%08" PRIx32 "\n", entry->iat_address);
    probe->mismatch = !record_missing_call(uc, probe, address);
}

#if VITA_GOG_RACE_PLAY
enum {
    REGISTER_WAVE_OPEN = 0x00422973, REGISTER_WAVE_HEADER = 0x004229e1, REGISTER_WAVE_HEADER_RETURN = 0x004229e6,
    REGISTER_WAVE_CLOSE_FAILED = 0x00422a01, REGISTER_WAVE_CLOSE = 0x00422a78,
    NATIVE_WAVE_HEADER = 0x74340000,
};

static bool read_guest_text(uc_engine *uc, uint32_t address, char *text, size_t capacity)
{
    if (uc_mem_read(uc, address, text, capacity) != UC_ERR_OK) return false;
    return memchr(text, 0, capacity) != NULL;
}

// 11.43: swrSound_RegisterSound (0x4227e0) builds its list of folders and a path in each folder with sprintf, for each of the 1167
// sounds of sounds.map: 10 of the 11.4 million instructions of the whole list (tools/auswertung/klangliste-pruefen.py), about 4 s at
// the start. The port searches its own list of the files instead. The game goes on behind the search and makes the entry, its number
// and its place in the hash table. Marker sound-search-emulated: as until 11.42. Written without leading zeros (special addresses).
enum { REGISTER_WAVE_SEARCH = 0x4228e3, REGISTER_WAVE_FOUND = 0x422987, REGISTER_WAVE_NOT_FOUND = 0x42298c };
static void on_search_wave(uc_engine *uc, uint64_t address, uint32_t size, void *data)
{
    enum { FOLDERS_22K = 0x4b7558, FOLDERS_11K = 0x4b751c, QUALITY_22K = 0x4b6d14, MUSIC_ROOT = 0xe9f300, MUSIC = 0x4b74f4,
        VOICE_ROOT = 0x4d55cc, VOICE = 0x4b7508, WAVE_FILE = 0x10 };
    (void)address;
    (void)size;
    Probe *probe = data;
    uint32_t sp, name_at, quality;
    char name[64], base[96], music_root[64], music[64], voice_root[64], voice[64], folders[sizeof(base) + 4 * 64];
    if (uc_reg_read(uc, UC_X86_REG_ESP, &sp) != UC_ERR_OK || uc_reg_read(uc, UC_X86_REG_EDI, &name_at) != UC_ERR_OK
        || uc_mem_read(uc, QUALITY_22K, &quality, sizeof(quality)) != UC_ERR_OK || !read_guest_text(uc, name_at, name, sizeof(name))
        || !read_guest_text(uc, quality ? FOLDERS_22K : FOLDERS_11K, base, sizeof(base))
        || !read_guest_text(uc, MUSIC_ROOT, music_root, sizeof(music_root)) || !read_guest_text(uc, MUSIC, music, sizeof(music))
        || !read_guest_text(uc, VOICE_ROOT, voice_root, sizeof(voice_root)) || !read_guest_text(uc, VOICE, voice, sizeof(voice))) return;
    snprintf(folders, sizeof(folders), "%s;%s%s;%s%s", base, music_root, music, voice_root, voice);
    unsigned missing;
    const Win32WaveProbe found = win32_file_search_wave(&probe->files, folders, name, &probe->registered_wave, &missing);
    if (found == WIN32_WAVE_FALLBACK) return;
    const uint32_t file = NATIVE_WAVE_HEADER, next = found == WIN32_WAVE_READY ? REGISTER_WAVE_FOUND : REGISTER_WAVE_NOT_FOUND;
    if ((found == WIN32_WAVE_READY && uc_mem_write(uc, sp + WAVE_FILE, &file, sizeof(file)) != UC_ERR_OK)
        || uc_reg_write(uc, UC_X86_REG_EIP, &next) != UC_ERR_OK) return;
    probe->native_waves += found == WIN32_WAVE_READY;
    probe->missing_waves += missing;
    ++probe->searched_waves;
}

// swrSound_RegisterSound uses its file only for the WAVE header. Leave bank
// allocation, fallback search order and descriptor calculations in the game.
static void on_register_wave(uc_engine *uc, uint64_t address, uint32_t size, void *data)
{
    Probe *probe = data;
    uint32_t sp, arg;
    if (uc_reg_read(uc, UC_X86_REG_ESP, &sp) != UC_ERR_OK
        || uc_mem_read(uc, sp, &arg, sizeof(arg)) != UC_ERR_OK) return;
    uint32_t result = 0;
    if (address == REGISTER_WAVE_HEADER_RETURN) {
        probe->last_wave_us = sceKernelGetProcessTimeWide();
        if (!probe->first_wave_us) probe->first_wave_us = probe->last_wave_us;
        if (probe->pending_wave && arg != NATIVE_WAVE_HEADER) {
            Win32WaveInfo wave;
            uint32_t out[4];
            if (uc_reg_read(uc, UC_X86_REG_EAX, &wave.bytes) == UC_ERR_OK && wave.bytes
                && uc_mem_read(uc, sp + 4, out, sizeof(out)) == UC_ERR_OK
                && uc_mem_read(uc, out[0], &wave.rate, sizeof(wave.rate)) == UC_ERR_OK
                && uc_mem_read(uc, out[1], &wave.bits, sizeof(wave.bits)) == UC_ERR_OK
                && uc_mem_read(uc, out[2], &wave.stereo, sizeof(wave.stereo)) == UC_ERR_OK
                && uc_mem_read(uc, out[3], &wave.offset, sizeof(wave.offset)) == UC_ERR_OK) {
                win32_file_remember_wave(&probe->files, probe->pending_wave, &wave);
            }
            probe->pending_wave = NULL;
        }
        return;
    }
    if (address == REGISTER_WAVE_OPEN) {
        const Win32WaveProbe wave = win32_file_probe_wave(uc, &probe->files, arg, &probe->registered_wave, &probe->pending_wave);
        if (wave == WIN32_WAVE_FALLBACK) return;
        if (wave == WIN32_WAVE_READY) {
            result = NATIVE_WAVE_HEADER;
            ++probe->native_waves;
        } else {
            ++probe->missing_waves;
        }
    } else if (arg != NATIVE_WAVE_HEADER) {
        return;
    } else if (address == REGISTER_WAVE_HEADER) {
        const Win32WaveInfo *wave = &probe->registered_wave;
        const uint32_t values[] = {wave->rate, wave->bits, wave->stereo, wave->offset};
        uint32_t out[4];
        if (uc_mem_read(uc, sp + 4, out, sizeof(out)) != UC_ERR_OK) goto fault;
        for (unsigned i = 0; i < 4; ++i) {
            if (uc_mem_write(uc, out[i], &values[i], sizeof(values[i])) != UC_ERR_OK) goto fault;
        }
        result = wave->bytes;
    }
    const uint32_t next = address + size;
    if (uc_reg_write(uc, UC_X86_REG_EAX, &result) == UC_ERR_OK
        && uc_reg_write(uc, UC_X86_REG_EIP, &next) == UC_ERR_OK) return;
fault:
    probe->mismatch = true;
    fputs("error=register_wave_header\n", probe->log);
    uc_emu_stop(uc);
}

enum { LOAD_WAVE = 0x00422f00, LOAD_WAVE_RETURN = 0x00422ca5, CRT_FILES = 0x00ecd500,
    OPEN_RACE_VOICE = 0x00422bdf, RACE_VOICE_SUCCESS = 0x00422cc2 };

static void on_load_wave(uc_engine *uc, uint64_t address, uint32_t size, void *data)
{
    (void)address;
    (void)size;
    Probe *probe = data;
    if (!probe->files.indexed_wave_opens) return;
    uint32_t sp, call[3], fd, page, handle, entry[9];
    if (uc_reg_read(uc, UC_X86_REG_ESP, &sp) != UC_ERR_OK
        || uc_mem_read(uc, sp, call, sizeof(call)) != UC_ERR_OK || call[0] != LOAD_WAVE_RETURN
        || !call[1] || call[1] > UINT32_MAX - 0x14 || !call[2] || call[2] > UINT32_MAX - 0x4c
        || uc_mem_read(uc, call[1] + 0x10, &fd, sizeof(fd)) != UC_ERR_OK || fd >= 2048
        || uc_mem_read(uc, CRT_FILES + (fd / 32) * 4, &page, sizeof(page)) != UC_ERR_OK || !page
        || page > UINT32_MAX - 32 * 36
        || uc_mem_read(uc, page + (fd % 32) * 36, &handle, sizeof(handle)) != UC_ERR_OK
        || uc_mem_read(uc, call[2] + 0x28, entry, sizeof(entry)) != UC_ERR_OK
        || !win32_audio_load_wave(&probe->files, entry[8], handle, entry[5], entry[0])) return;

    // This caller closes the FILE immediately, including on failure. A positioned
    // native read leaves the CRT state intact for the original close routine.
    const uint32_t result = 1;
    sp += 4;
    if (uc_reg_write(uc, UC_X86_REG_EAX, &result) != UC_ERR_OK
        || uc_reg_write(uc, UC_X86_REG_ESP, &sp) != UC_ERR_OK
        || uc_reg_write(uc, UC_X86_REG_EIP, &call[0]) != UC_ERR_OK) {
        probe->mismatch = true;
        fputs("error=load_wave_return\n", probe->log);
        uc_emu_stop(uc);
    }
}

static void on_race_voice(uc_engine *uc, uint64_t address, uint32_t size, void *data)
{
    (void)address;
    (void)size;
    Probe *probe = data;
    if (!probe->files.indexed_wave_opens) return;
    // 11.90 (Punkt 81): not only in the race. The game thread opened and read the announcer's first line in the camera flight itself, and
    // in 4 of 17 flights on the OLED the picture stood still for 2.2 to 3.9 s there. Nothing in the game waits for the end of a load:
    // the announcer counts the length from the sound list (0x44a930), a channel asks its source only whether it plays (0x4850c0).
    const bool racing = probe->input.race_active || probe->input.drive_override;
    if (!racing && (!probe->files.async_outside_race || !race_drive_outside_race(uc))) return;
    uint32_t sp, path, sound, entry[10];
    char native[WIN32_NATIVE_PATH_SIZE];
    if (uc_reg_read(uc, UC_X86_REG_ESP, &sp) != UC_ERR_OK
        || uc_reg_read(uc, UC_X86_REG_ESI, &sound) != UC_ERR_OK || !sound || sound > UINT32_MAX - 0x4c
        || uc_mem_read(uc, sp, &path, sizeof(path)) != UC_ERR_OK
        || uc_mem_read(uc, sound + 0x24, entry, sizeof(entry)) != UC_ERR_OK || (entry[0] & 9)
        || !win32_file_voice_path(uc, &probe->files, path, entry[6], entry[1], native)
        || !win32_audio_queue_voice(entry[9], native, entry[6], entry[1], probe->files.measure_wave_io)) return;
    if (!racing) fprintf(probe->log, "voice_outside_race load=%u bytes=%" PRIu32 " path=%s\n", race_drive_load_count(), entry[1], native);

    // This path already allocated the source. Match the original loaded bit
    // and use its success epilogue after dropping the pending fileOpen arguments.
    entry[0] |= 1;
    sp += 8;
    const uint32_t next = RACE_VOICE_SUCCESS;
    if (uc_mem_write(uc, sound + 0x24, entry, sizeof(entry[0])) != UC_ERR_OK
        || uc_reg_write(uc, UC_X86_REG_ESP, &sp) != UC_ERR_OK
        || uc_reg_write(uc, UC_X86_REG_EIP, &next) != UC_ERR_OK) {
        probe->mismatch = true;
        fputs("error=defer_race_voice\n", probe->log);
        uc_emu_stop(uc);
    }
}

static bool install_wave_probe(uc_engine *uc, Probe *probe)
{
    static const struct { uint32_t site; uint8_t length; uint8_t code[5]; } calls[] = {
        {REGISTER_WAVE_OPEN, 3, {0xff, 0x51, 0x30}},
        {REGISTER_WAVE_HEADER, 5, {0xe8, 0xba, 0x27, 0x06, 0x00}},
        {REGISTER_WAVE_HEADER_RETURN, 2, {0x8b, 0xc8}},
        {REGISTER_WAVE_CLOSE_FAILED, 3, {0xff, 0x51, 0x34}},
        {REGISTER_WAVE_CLOSE, 3, {0xff, 0x50, 0x34}},
    };
    for (unsigned i = 0; i < sizeof(calls) / sizeof(calls[0]); ++i) {
        uint8_t actual[5];
        if (uc_mem_read(uc, calls[i].site, actual, calls[i].length) != UC_ERR_OK
            || memcmp(actual, calls[i].code, calls[i].length)) return true;
    }
    for (unsigned i = 0; i < sizeof(calls) / sizeof(calls[0]); ++i) {
        uc_hook hook;
        if (uc_hook_add(uc, &hook, UC_HOOK_CODE, on_register_wave, probe, calls[i].site, calls[i].site) != UC_ERR_OK) return false;
    }
    if (sceIoRemove("ux0:/data/SW_RACER/sound-search-emulated.txt") < 0) {
        // mov eax, [0x4b6d14] at the start of the search, mov ebx, 1 and test ebx, ebx behind it
        static const uint8_t search[] = {0xa1, 0x14, 0x6d, 0x4b, 0x00}, behind[] = {0xbb, 1, 0, 0, 0, 0x85, 0xdb};
        uint8_t start[sizeof(search)], end[sizeof(behind)];
        uc_hook hook;
        if (uc_mem_read(uc, REGISTER_WAVE_SEARCH, start, sizeof(start)) == UC_ERR_OK && !memcmp(start, search, sizeof(start))
            && uc_mem_read(uc, REGISTER_WAVE_FOUND, end, sizeof(end)) == UC_ERR_OK && !memcmp(end, behind, sizeof(end))
            && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_search_wave, probe, REGISTER_WAVE_SEARCH, REGISTER_WAVE_SEARCH) != UC_ERR_OK)
            return false;
    }
    static const uint8_t load[] = {0x56, 0x57, 0x8b, 0x7c, 0x24, 0x10};
    uint8_t actual[sizeof(load)];
    uc_hook hook;
    if (uc_mem_read(uc, LOAD_WAVE, actual, sizeof(actual)) == UC_ERR_OK && !memcmp(actual, load, sizeof(load))
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_load_wave, probe, LOAD_WAVE, LOAD_WAVE) != UC_ERR_OK) return false;

    static const uint8_t open[] = {0xff, 0x52, 0x30};
    static const uint8_t success[] = {0xb8, 1, 0, 0, 0, 0x5f, 0x5e, 0x5d, 0x5b, 0x81, 0xc4, 0x80, 2, 0, 0, 0xc3};
    uint8_t epilogue[sizeof(success)];
    if (uc_mem_read(uc, OPEN_RACE_VOICE, actual, sizeof(open)) != UC_ERR_OK || memcmp(actual, open, sizeof(open))
        || uc_mem_read(uc, RACE_VOICE_SUCCESS, epilogue, sizeof(epilogue)) != UC_ERR_OK
        || memcmp(epilogue, success, sizeof(epilogue))) return true;
    return uc_hook_add(uc, &hook, UC_HOOK_CODE, on_race_voice, probe, OPEN_RACE_VOICE, OPEN_RACE_VOICE) == UC_ERR_OK;
}
#endif

#if VITA_GOG_RACE_PLAY
static void boonta_count_world_draw(uc_engine *uc, Win32Draw *draw, uint32_t sp, const uint32_t *frame,
    unsigned before)
{
    enum { DRAW_LIST_RETURN = 0x0048a3b8, FACE_LIST_RETURN = 0x0048e47a, CALLER_OFFSET = 44 };
    if (frame[0] != DRAW_LIST_RETURN || draw->drawn_batches == before) return;
    uint32_t caller;
    const void *private = race_tick_view_stack_at(sp + CALLER_OFFSET, sizeof(caller));
    if (private) memcpy(&caller, private, sizeof(caller));
    else if (uc_mem_read(uc, sp + CALLER_OFFSET, &caller, sizeof(caller)) != UC_ERR_OK) return;
    if (caller != FACE_LIST_RETURN) return;
    unsigned kind = face_pack_boonta_take_kind(frame[5], frame[7]);
    if (!kind && race_drive_boonta_world() == BOONTA_WORLD_EMPTY) kind = BOONTA_FACE_HUD;
    const unsigned draws = draw->drawn_batches - before;
    if (kind & BOONTA_FACE_WORLD) draw->boonta_world_draws += draws;
    if (kind & BOONTA_FACE_HUD) draw->boonta_hud_draws += draws;
    if (kind == (BOONTA_FACE_WORLD | BOONTA_FACE_HUD)) draw->boonta_mixed_draws += draws;
}
#endif

#if VITA_GOG_RACE_PLAY
static bool join_parallel_scene(Probe *probe)
{
    const unsigned sample = render_thread_producer_sample();
    const uint64_t began = render_thread_producer_span(sample, PRODUCER_SCENE_JOIN, 0);
    const bool ready = race_tick_scene_tail_join();
    win32_draw_deferred_flip_end(&probe->draw);
#if VITA_GOG_FACE_PACK
    if (probe->face_present_pending) {
        face_pack_presented(probe->face_present_detail);
        probe->face_present_pending = false;
    }
#endif
    if (began) render_thread_producer_span(sample, PRODUCER_SCENE_JOIN, began);
    return ready;
}

// 10.35: race_tick.c waits for a menu picture of CPU2 before the game loads or frees memory (menu_memory_event), in a Unicorn hook
// or in the dispatcher. As before a Direct3D call (on_com_method_body): a failed join stops the game.
bool race_tick_join_parallel(void *user)
{
    Probe *probe = user;
    if (!probe) return false;
    if (join_parallel_scene(probe)) return true;
    probe->mismatch = true;
    return false;
}
#endif

static void on_com_method_body(uc_engine *uc, uint64_t address, uint32_t size, void *data)
{
    (void)size;
    Probe *probe = data;
    FILE *log = probe->log;
    bool input = address >= WIN32_INPUT_THUNK_BASE;
    unsigned thunk = (unsigned)(address - (input ? WIN32_INPUT_THUNK_BASE : WIN32_DRAW_THUNK_BASE));
    unsigned stride = input ? WIN32_INPUT_THUNK_STRIDE : WIN32_DRAW_THUNK_STRIDE;
    unsigned slots = input ? WIN32_INPUT_METHOD_SLOTS : WIN32_DRAW_METHOD_SLOTS;
    unsigned index = thunk / stride;
    unsigned interface = index / slots;
    unsigned slot = index % slots;
    const char *type = input ? win32_input_interface_name(interface) : win32_draw_interface_name(interface);
    const char *name = input ? win32_input_method_name(interface, slot) : win32_draw_method_name(interface, slot);
    unsigned count = input ? win32_input_method_args(interface, slot) : win32_draw_method_args(interface, slot);
    if (thunk % stride != 0 || !probe->inside_win_main) {
        fputs("error=invalid_com_thunk\n", log);
        probe->mismatch = true;
        check(log, "stop_at_invalid_com_thunk", uc_emu_stop(uc));
        return;
    }
    if (count == 0) {
        fprintf(log, "unimplemented_com=%s::%s slot=%u\n", type,
            name != NULL ? name : "unknown", slot);
        probe->mismatch = !record_missing_call(uc, probe, address);
        return;
    }
    uint32_t sp, frame[1 + MAX_IMPORT_ARGS];
    size_t bytes = sizeof(frame[0]) * (1 + count);
    if (!check(log, "read_draw_esp", uc_reg_read(uc, UC_X86_REG_ESP, &sp))
        || sp < STACK_BASE || sp > STACK_BASE + STACK_SIZE - bytes
        || !check(log, "read_draw_frame", uc_mem_read(uc, sp, frame, bytes))) {
        probe->mismatch = true;
        check(log, "stop_at_invalid_draw_frame", uc_emu_stop(uc));
        return;
    }
#if VITA_GOG_RACE_PLAY
    const bool flip = !input && interface == WIN32_DIRECTDRAW_SURFACE4 && slot == 11;
    if (flip && race_view_serial_stop_flip(uc, (uint32_t)address, frame[0])) return;
    if (!input && !flip && race_tick_scene_tail_running()) {
        fprintf(log, "race_scene_parallel_consumer method=%s caller=%08" PRIx32 "\n", name, frame[0]);
        if (!join_parallel_scene(probe)) {
            probe->mismatch = true;
            check(log, "stop_at_parallel_render_failure", uc_emu_stop(uc));
            return;
        }
    }
#endif
    Win32GuestCallback callback = {0};
    if (!input && interface == WIN32_DIRECT3D3 && slot == 3 && !vita_graphics_open(&probe->graphics, log)) {
        probe->mismatch = true;
        check(log, "stop_at_graphics_failure", uc_emu_stop(uc));
        return;
    }
#if VITA_GOG_RACE_PLAY
    if (!input && interface == WIN32_DIRECT3D3 && slot == 3) movie_start_begin(&probe->graphics, log, probe->files.root);
#endif
    uint32_t result;
    if (input) {
        uint64_t started = sceKernelGetProcessTimeWide();
#if VITA_GOG_BUDGET_PROFILE
        guest_pc_profile_set_domain(PROFILE_WIN32);
#endif
#if VITA_GOG_RACE_PLAY
        race_tick_outside_enter(RACE_OUTSIDE_INPUT | (interface & 0xff) << 8 | (slot & 0xff), name);
#endif
        result = win32_input_call(uc, &probe->input, interface, slot, frame + 1, &callback);
#if VITA_GOG_RACE_PLAY
        race_tick_outside_phase(RACE_OUTSIDE_HOST);
#endif
#if VITA_GOG_BUDGET_PROFILE
        guest_pc_profile_set_domain(PROFILE_GUEST);
#endif
        probe->win32_host_us += sceKernelGetProcessTimeWide() - started;
    } else {
        uint64_t started = sceKernelGetProcessTimeWide();
#if defined(VITA_GOG_MATRIX_RECOMP) || VITA_GOG_CLIP_RACE_REPLAY || VITA_GOG_CLIP_LIVE
        unsigned preceding_frames = probe->draw.gpu_frames;
#endif
#if VITA_GOG_BUDGET_PROFILE
        guest_pc_profile_set_domain(PROFILE_GRAPHICS);
#endif
#if VITA_GOG_RACE_PLAY
        const unsigned preceding_frames_outside = probe->draw.gpu_frames;
        const unsigned boonta_before = race_tick_scene_tail_running() ? 0 : probe->draw.drawn_batches;
        const RenderProducerSpan draw_span = interface == WIN32_DIRECTDRAW_SURFACE4 && slot == 5
            ? PRODUCER_FILL : interface == WIN32_D3D_DEVICE3 && slot == 9 ? PRODUCER_BEGIN_GPU : PRODUCER_SPANS;
        const unsigned sample = draw_span != PRODUCER_SPANS ? render_thread_producer_sample() : 0;
        const uint64_t began = sample ? render_thread_producer_span(sample, draw_span, 0) : 0;
#endif
#if VITA_GOG_RACE_PLAY
        race_tick_outside_enter(RACE_OUTSIDE_DRAW | (interface & 0xff) << 8 | (slot & 0xff), name);
#endif
        result = win32_draw_call(uc, &probe->draw, interface, slot, frame[0], frame + 1, &callback);
#if VITA_GOG_RACE_PLAY
        // After a present the port finishes the frame here (reports, menu script, captures).
        race_tick_outside_phase(probe->draw.gpu_frames != preceding_frames_outside ? RACE_OUTSIDE_FRAME_END : RACE_OUTSIDE_HOST);
#endif
#if VITA_GOG_RACE_PLAY
        if (began) render_thread_producer_span(sample, draw_span, began);
        if (flip && !race_tick_scene_tail_running()) win32_draw_deferred_flip_end(&probe->draw);
        if (interface == WIN32_D3D_DEVICE3 && slot == 29 && race_drive_boonta_world() != BOONTA_WORLD_OFF) {
            boonta_count_world_draw(uc, &probe->draw, sp, frame, boonta_before);
        }
#endif
#if VITA_GOG_BUDGET_PROFILE
        guest_pc_profile_set_domain(PROFILE_GUEST);
#endif
        const uint64_t draw_us = sceKernelGetProcessTimeWide() - started;
        probe->graphics_host_us += draw_us;
#ifdef VITA_GOG_MATRIX_RECOMP
        if (probe->draw.gpu_frames != preceding_frames) {
            matrix_recomp_presented();
        }
#endif
#if VITA_GOG_CLIP_RACE_REPLAY
        if (probe->draw.gpu_frames != preceding_frames) {
            clip_race_replay_presented(uc);
        }
#endif
#if VITA_GOG_CLIP_LIVE
        if (probe->draw.gpu_frames != preceding_frames) {
            clip_live_presented();
        }
#endif
#if VITA_GOG_RACE_DRIVE
        if (probe->draw.gpu_frames != preceding_frames) {
#if VITA_GOG_RACE_PLAY
            if (race_drive_boonta_world() != BOONTA_WORLD_OFF && !race_tick_scene_tail_running()) {
                const unsigned raced = race_tick_boonta_frame();
                const unsigned world = probe->draw.boonta_world_draws - probe->draw.boonta_previous_world;
                const unsigned all = probe->draw.drawn_batches - probe->draw.boonta_previous_draws;
                const unsigned hud = probe->draw.boonta_hud_draws - probe->draw.boonta_previous_hud;
                const unsigned mixed = probe->draw.boonta_mixed_draws - probe->draw.boonta_previous_mixed;
                if (raced && (raced <= 128 || raced % 64 == 0)) {
                    fprintf(log, "boonta_present frame=%u world_draws=%u hud_draws=%u mixed_draws=%u unclassified_draws=%u swap=%u\n",
                        raced, world, hud, mixed, all + mixed - world - hud, gpu_timing_input_frame());
                }
                probe->draw.boonta_previous_world = probe->draw.boonta_world_draws;
                probe->draw.boonta_previous_hud = probe->draw.boonta_hud_draws;
                probe->draw.boonta_previous_mixed = probe->draw.boonta_mixed_draws;
                probe->draw.boonta_previous_draws = probe->draw.drawn_batches;
            }
            const uint64_t diagnostic_start = race_drive_frame_cost_active() ? sceKernelGetProcessTimeWide() : 0;
            if (!preceding_frames) {
                win32_files_save_wave_cache(&probe->files, log);
                win32_files_report_cached_paths(&probe->files, log, "startup");
                fprintf(log, "startup_first_frame_us=%" PRIu64 " native_waves=%u missing_waves=%u searched_waves=%u"
                    " sound_list_us=%" PRIu64 "\n", sceKernelGetProcessTimeWide() - probe->guest_started, probe->native_waves,
                    probe->missing_waves, probe->searched_waves, probe->last_wave_us - probe->first_wave_us);
                win32_input_menu_shown(&probe->input, log);
                fflush(log);
            }
#endif
#if VITA_GOG_RACE_PLAY
            const bool driving = probe->input.drive_override;
            const bool detailed_frame = driving && !race_drive_quiet_frame();
#else
            const bool driving __attribute__((unused)) = probe->input.drive_override;
            const bool detailed_frame __attribute__((unused)) = driving;
#endif
#if VITA_GOG_FACE_PACK
#if VITA_GOG_RACE_PLAY
            if (race_tick_scene_tail_running()) {
                probe->face_present_pending = true;
                probe->face_present_detail = detailed_frame;
            } else
#endif
                face_pack_presented(detailed_frame);
#endif
#if VITA_GOG_LIGHT_REPLAY
            light_replay_present(uc, detailed_frame);
#endif
#if VITA_GOG_MODEL_COLOR
            model_color_present(detailed_frame);
#endif
#if VITA_GOG_CAMERA_PROJECTION
            camera_projection_present(detailed_frame);
#endif
#if VITA_GOG_FACE_GEOMETRY
            face_geometry_present(detailed_frame);
#endif
#if VITA_GOG_MESH_TRANSFORM
            mesh_transform_present(detailed_frame);
#endif
#if VITA_GOG_COLLISION_LIVE
            if (!probe->original_vehicle_session) collision_live_present(detailed_frame);
#endif
#if VITA_GOG_SPLINE_MATRIX
            if (!probe->original_vehicle_session) spline_matrix_present(driving, detailed_frame);
#endif
#if VITA_GOG_LIVE_INDEX_CACHE
            vita_graphics_index_present(log, detailed_frame);
#endif
#if VITA_GOG_TRACK_CACHE
            track_cache_present(log, detailed_frame);
#endif
#if VITA_GOG_MESH_FACE_BATCH
            mesh_face_batch_present(detailed_frame);
#endif
#if VITA_GOG_WORLD_CULL
            world_cull_present(detailed_frame);
#endif
#if VITA_GOG_RACE_SCENE
#if VITA_GOG_RACE_PLAY
            if (!race_tick_scene_tail_running())
#endif
                race_tick_scene_present(probe->draw.drawn_batches, probe->draw.drawn_triangles);
#endif
            win32_files_report_wave_io(&probe->files, log);
            win32_files_report_pictures(&probe->files, log);
#if VITA_GOG_RACE_PLAY
            if (probe->input.drive_override && !probe->cached_paths_reported) {
                win32_files_report_cached_paths(&probe->files, log, "race-start");
                probe->cached_paths_reported = true;
            }
#endif
#if VITA_GOG_RACE_PLAY
            race_view_serial_logical_flip(render_thread_last_frame());
            account_present(probe, uc);
#endif
            race_drive_present(uc, probe->graphics_host_us, probe->win32_host_us);
#if VITA_GOG_RACE_PLAY
            limit_pictures(uc, log, &probe->input, probe->draw.menu_color_clears);
            if (diagnostic_start) {
                race_drive_report_frame_cost(draw_us, sceKernelGetProcessTimeWide() - diagnostic_start, probe->win32_host_us);
            }
            if (callback.address == 0 && vita_audio_take_stream_event()) {
                callback.address = WIN32_AUDIO_STREAM_PUMP;
            }
            if (callback.address == 0) {
                callback.address = race_drive_menu_scene_request(uc, callback.args);
                if (callback.address) callback.count = 2;
            }
            if (callback.address == 0) {
                unsigned count = 0;
                callback.address = race_drive_dust_request(uc, callback.args, &count);
                if (callback.address) callback.count = count;
            }
#endif
        }
#endif
        if (result == 0 && (interface == WIN32_DIRECTDRAW || interface == WIN32_DIRECTDRAW4) && slot == 21) {
            probe->window.cursor_width = (int32_t)frame[2];
            probe->window.cursor_height = (int32_t)frame[3];
        }
    }
    bool log_call;
    if (input) {
        if (interface == WIN32_INPUT_JOYSTICK && (slot == 9 || slot == 25)) {
            log_call = result != 0 || probe->input.joystick_reads <= (slot == 25 ? 0 : 1);
        } else {
            log_call = slot != 10 || result != 0 || probe->input.event_reads <= 1;
        }
    } else {
        unsigned calls = ++probe->draw_method_calls[interface][slot];
        bool error = (result & UINT32_C(0x80000000)) != 0;
        if (error) {
            ++probe->draw_method_errors;
        }
        log_call = calls <= 6 || (error && probe->draw_method_errors <= 12);
    }
    if (log_call) {
        fprintf(log, "com=%s::%s this=0x%08" PRIx32 " result=0x%08" PRIx32 " return=0x%08" PRIx32 "\n",
            type, name, frame[1], result, frame[0]);
    }
    ++probe->reached;
    if (callback.address != 0) {
        schedule_guest_call(probe, callback, frame[0], sp + bytes, result);
        probe->mismatch = !check(log, "stop_for_draw_callback", uc_emu_stop(uc));
    } else if (!check(log, "write_draw_result", uc_reg_write(uc, UC_X86_REG_EAX, &result))) {
        probe->mismatch = true;
        check(log, "stop_at_invalid_draw_result", uc_emu_stop(uc));
    }
}

static bool on_memory_fault(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
    int64_t value, void *data)
{
    (void)value;
    Probe *probe = data;
    uint32_t pc = 0;
    uc_reg_read(uc, UC_X86_REG_EIP, &pc);
    fprintf(probe->log, "memory_fault type=%d address=0x%08" PRIx64 " size=%d pc=0x%08" PRIx32 "\n",
        type, address, size, pc);
    return false;
}

static void report_jit_sample(Probe *probe)
{
    const UnicornVitaProfile current = unicorn_vita_profile;
    const UnicornVitaProfile previous = probe->jit_last_sample;
    const UnicornVitaTiming *timing[] = {
        &current.open_domain, &current.close_domain, &current.sync_domain, &current.translate,
    };
    const UnicornVitaTiming *prior[] = {
        &previous.open_domain, &previous.close_domain, &previous.sync_domain, &previous.translate,
    };
    const char *names[] = {"open", "close", "sync", "translate"};
    fprintf(probe->log, "jit_sample cache_bytes=%" PRIu32 " cache_flushes=%" PRIu32,
        current.cache_bytes, current.cache_flushes - previous.cache_flushes);
    for (unsigned i = 0; i < sizeof(timing) / sizeof(timing[0]); ++i) {
        fprintf(probe->log, " %s=%" PRIu32 "/%" PRIu32 "/%" PRIu64, names[i],
            timing[i]->calls - prior[i]->calls, timing[i]->samples - prior[i]->samples,
            timing[i]->sample_us - prior[i]->sample_us);
    }
    fputc('\n', probe->log);
    probe->jit_last_sample = current;
}

static void sample_guest_activity(uc_engine *uc, Probe *probe)
{
    uint64_t now = sceKernelGetProcessTimeWide();
    if (now - probe->guest_last_report >= 5000000) {
#if VITA_GOG_RACE_PLAY
        if (session_profile) sample_session(probe, now);
#endif
        struct mallinfo host_heap = mallinfo();
        uint32_t sp, caller = 0;
        if (uc_reg_read(uc, UC_X86_REG_ESP, &sp) == UC_ERR_OK) {
            uc_mem_read(uc, sp, &caller, sizeof(caller));
        }
        fprintf(probe->log, "guest_progress_us=%" PRIu64 " caller=0x%08" PRIx32
            " imports=%u surfaces=%u heap_committed=%" PRIu32
            " heap_used=%lu heap_free=%lu cache_hits=%u\n",
            now - probe->guest_started, caller, probe->reached, probe->draw.created_surfaces,
            probe->win32_heap.committed, (unsigned long)host_heap.uordblks,
            (unsigned long)host_heap.fordblks, probe->files.cache_hits);
        if (probe->draw.gpu_frames != 0) {
            SceKernelThreadInfo thread = {.size = sizeof(thread)};
            const int status = sceKernelGetThreadInfo(sceKernelGetThreadId(), &thread);
            fprintf(probe->log, "guest_thread status=%d cpu=%d affinity=0x%08" PRIx32 "\n",
                status, status < 0 ? -1 : thread.currentCpuId, (uint32_t)thread.currentCpuAffinityMask);
            fprintf(probe->log, "frame_sample_us=%" PRIu64 " frames=%u native_graphics_us=%" PRIu64
                " win32_host_us=%" PRIu64 " cpu_mhz=%d gpu_mhz=%d bus_mhz=%d xbar_mhz=%d\n",
                now - probe->guest_last_report, probe->draw.gpu_frames - probe->graphics_last_sample_frames,
                probe->graphics_host_us - probe->graphics_last_sample_us,
                probe->win32_host_us - probe->win32_last_sample_us, scePowerGetArmClockFrequency(),
                scePowerGetGpuClockFrequency(), scePowerGetBusClockFrequency(), scePowerGetGpuXbarClockFrequency());
        }
        report_jit_sample(probe);
#if !VITA_GOG_BUDGET_PROFILE
        report_guest_pc_profile(probe->log);
#endif
#if VITA_GOG_RACE_PLAY
        if ((!probe->input.race_active && !probe->input.drive_override)
            || (gog_isolated_saves && !gog_headless_benchmark)) input_latency_drain(probe->log);
#endif
        probe->graphics_last_sample_frames = probe->draw.gpu_frames;
        probe->graphics_last_sample_us = probe->graphics_host_us;
        probe->win32_last_sample_us = probe->win32_host_us;
#if VITA_GOG_RACE_PLAY
        race_report_periodic_flush(probe->log);
#else
        fflush(probe->log);
#endif
        probe->guest_last_report = now;
    }
    uint64_t limit = probe->draw.gpu_frames == 0 ? UINT64_C(205000000) : UINT64_C(480000000);
#if VITA_GOG_RACE_PLAY
    // A cold sound bank may still be reading the individual assets on the memory card.
    if (!probe->draw.gpu_frames && vita_audio_available()) limit = UINT64_C(315000000);
    if (session_profile && probe->draw.gpu_frames) limit = UINT64_C(600000000);
    if (gog_headless_benchmark && race_drive_benchmark_laps_started()) {
        // Include asset loading and keep the three-lap budget through final report and teardown.
        limit = UINT64_C(2100000000);
    } else if (race_drive_autopilot_pod()) {
        limit = UINT64_C(960000000);
    }
    // A manually controlled game can outlast the diagnostic session limit.
    if (!gog_headless_benchmark && !session_profile && probe->draw.gpu_frames) return;
#endif
    uint64_t films = 0;
#if VITA_GOG_RACE_PLAY
    // Since 11.64 the first 3D picture comes after the start films. All three take 290 s, almost the whole limit.
    films = probe->films_us + movie_start_us();
#endif
    if (now - probe->guest_started >= limit + films) {
        fputs("error=guest_wall_time_limit\n", probe->log);
        probe->mismatch = true;
        check(probe->log, "stop_at_guest_wall_time_limit", uc_emu_stop(uc));
    }
}

// 09.02 (marker menu-outside): the hooks run inside guest execution; their host work counts as port work, the
// Win32 call itself under its own code (race_tick_outside_enter).
static void on_import(uc_engine *uc, uint64_t address, uint32_t size, void *data)
{
#if VITA_GOG_RACE_PLAY
    const uint32_t outside_before = race_tick_outside_phase(RACE_OUTSIDE_HOST);
#endif
    on_import_body(uc, address, size, data);
#if VITA_GOG_RACE_PLAY
    race_tick_outside_phase(outside_before);
#endif
}

static void on_com_method(uc_engine *uc, uint64_t address, uint32_t size, void *data)
{
#if VITA_GOG_RACE_PLAY
    const uint32_t outside_before = race_tick_outside_phase(RACE_OUTSIDE_HOST);
    // The end of the picture behind the flip is in none of the two time counters; the ledger of the emulator takes it as host time.
    enum { SURFACE_FLIP = WIN32_DRAW_THUNK_BASE + (WIN32_DIRECTDRAW_SURFACE4 * WIN32_DRAW_METHOD_SLOTS + 11) * WIN32_DRAW_THUNK_STRIDE };
    const Probe *const probe = data;
    const uint64_t began = address == SURFACE_FLIP ? sceKernelGetSystemTimeWide() : 0;
    const uint64_t counted = probe->graphics_host_us + probe->win32_host_us;
#endif
    on_com_method_body(uc, address, size, data);
#if VITA_GOG_RACE_PLAY
    if (began) unicorn_ledger_host(sceKernelGetSystemTimeWide() - began - (probe->graphics_host_us + probe->win32_host_us - counted));
    race_tick_outside_phase(outside_before);
#endif
}

static bool setup_import_hooks(uc_engine *uc, Probe *probe)
{
    uc_hook import_hook, fault_hook, unimplemented_hook, draw_hook, input_hook;
    FILE *log = probe->log;
    if (!check(log, "map_imports", uc_mem_map(uc, IMPORT_BASE, PAGE_SIZE, UC_PROT_READ | UC_PROT_EXEC))) {
        return false;
    }
    for (unsigned i = 0; i < IMPORT_COUNT; ++i) {
        // The host provides EAX. The guest uses the import's own stack cleanup convention.
        const uint8_t stub[] = {system_exports[i].caller_cleanup ? 0xc3 : 0xc2,
            (uint8_t)(4 * imports[i].arg_count), 0};
        if (!check(log, "write_import", uc_mem_write(uc, import_address(i), stub, sizeof(stub)))) {
            return false;
        }
    }
    if (probe->unimplemented->count != 0) {
        uint8_t traps[MAX_UNIMPLEMENTED_IMPORTS];
        // HLT provides a harmless fallback for a slot if its code hook is bypassed.
        memset(traps, 0xf4, probe->unimplemented->count);
        if (!check(log, "map_unimplemented_imports", uc_mem_map(uc, UNIMPLEMENTED_IMPORT_BASE,
            PAGE_SIZE, UC_PROT_READ | UC_PROT_EXEC))
            || !check(log, "write_unimplemented_imports", uc_mem_write(uc, UNIMPLEMENTED_IMPORT_BASE,
                traps, probe->unimplemented->count))
            || !check(log, "unimplemented_import_hook", uc_hook_add(uc, &unimplemented_hook,
                UC_HOOK_CODE, on_unimplemented_import, probe,
                UNIMPLEMENTED_IMPORT_BASE, UNIMPLEMENTED_IMPORT_BASE + probe->unimplemented->count - 1))) {
            return false;
        }
    }
    const uint8_t callback_halt = 0xf4;
    if (!win32_draw_setup(uc, &probe->draw)) {
        fputs("error=setup_draw_interfaces\n", log);
        return false;
    }
    if (!win32_input_setup(uc)) {
        fputs("error=setup_input_interfaces\n", log);
        return false;
    }
#if VITA_GOG_RACE_PLAY
    if (!win32_audio_install(uc, log) || !install_wave_probe(uc, probe)) {
        fputs("error=setup_audio_interfaces\n", log);
        return false;
    }
#endif
#ifdef VITA_GOG_MATRIX_RECOMP
    if (!matrix_recomp_install(uc, log)) {
        fputs("error=matrix_recomp_hooks\n", log);
        return false;
    }
#endif
#if VITA_GOG_CLIP_RACE_REPLAY
    if (!clip_race_replay_install(uc, log)) {
        fputs("error=clip_race_replay_hooks\n", log);
        return false;
    }
#endif
    return check(log, "draw_hook", uc_hook_add(uc, &draw_hook, UC_HOOK_CODE, on_com_method, probe,
        WIN32_DRAW_THUNK_BASE, WIN32_DRAW_THUNK_BASE + WIN32_DRAW_INTERFACE_COUNT
            * WIN32_DRAW_METHOD_SLOTS * WIN32_DRAW_THUNK_STRIDE - 1))
        && check(log, "input_hook", uc_hook_add(uc, &input_hook, UC_HOOK_CODE, on_com_method, probe,
            WIN32_INPUT_THUNK_BASE, WIN32_INPUT_THUNK_BASE + WIN32_INPUT_INTERFACE_COUNT
                * WIN32_INPUT_METHOD_SLOTS * WIN32_INPUT_THUNK_STRIDE - 1))
        && check(log, "write_callback_return", uc_mem_write(uc, CALLBACK_RETURN, &callback_halt, 1))
        && check(log, "import_hook", uc_hook_add(uc, &import_hook, UC_HOOK_CODE, on_import, probe,
            IMPORT_BASE, IMPORT_BASE + IMPORT_COUNT * IMPORT_STRIDE - 1))
        && check(log, "memory_fault_hook", uc_hook_add(uc, &fault_hook, UC_HOOK_MEM_INVALID,
            on_memory_fault, probe, 1, 0));
}

static bool execute_guest_range(uc_engine *uc, Probe *probe, uint32_t next, uint32_t until, size_t limit);
// Point 9 diagnostic (08.86): nesting of guest ranges and stops inside traced transition bridges.
static unsigned guest_range_depth, trace_guest_stops;

#if VITA_GOG_RACE_PLAY
static bool prepare_replayed_race_view(uc_engine *uc, Probe *probe);

static bool execute_race_view(uc_engine *uc, void *owner, uint32_t begin, uint32_t end, uint32_t *resume)
{
    Probe *probe = owner;
    if (!begin) return prepare_replayed_race_view(uc, probe);
    return execute_guest_range(uc, probe, begin, end, 0)
        && uc_reg_read(uc, UC_X86_REG_EIP, resume) == UC_ERR_OK
        && race_view_serial_boundary(*resume);
}
#endif

// 10.61 (menu sound): guest callbacks (window messages such as the arrow keys of the menus, audio and enumeration callbacks)
// run without an instruction limit, as on Windows. Until 10.60 they ran with 5000000. For a limit Unicorn 2.1.4 installs a
// count hook, and the next run without a limit (every bridge, the main loop) deletes it and drops the whole translation
// cache (uc_emu_start: "we have to drop all translated blocks"). Each key press then cost two cache flushes and the
// re-translation of every block the menu still runs on Unicorn (race_slow_bridge pc=00468444 about 22 ms, about 110 to
// 170 ms of translation per flush in the following frames). Exceeding the limit always ended the game, so no working
// path relied on it. Marker callback-limit: 5000000 as until 10.60 (counter-check).
static size_t guest_callback_limit;

static bool call_guest(uc_engine *uc, Probe *probe, const Win32GuestCallback *callback, uint32_t *result)
{
    FILE *log = probe->log;
    uc_context *context = NULL;
    uint32_t sp, ip;
    uint32_t frame[1 + WIN32_CALLBACK_ARGUMENTS] = {CALLBACK_RETURN};
    size_t bytes = sizeof(frame[0]) * (1 + callback->count);
    if (probe->callback_depth >= 4 || callback->count > WIN32_CALLBACK_ARGUMENTS
        || callback->address < IMAGE_BASE || callback->address >= IMAGE_BASE + IMAGE_SIZE) {
        fputs("error=invalid_guest_callback\n", log);
        return false;
    }
    memcpy(frame + 1, callback->args, bytes - sizeof(frame[0]));
    if (!check(log, "alloc_window_context", uc_context_alloc(uc, &context))) {
        return false;
    }
    bool passed = check(log, "save_window_context", uc_context_save(uc, context))
        && check(log, "read_callback_esp", uc_reg_read(uc, UC_X86_REG_ESP, &sp))
        && sp >= STACK_BASE + bytes && sp <= STACK_BASE + STACK_SIZE;
    if (passed) {
        sp -= bytes;
        ++probe->callback_depth;
        passed = check(log, "write_callback_frame", uc_mem_write(uc, sp, frame, bytes))
            && check(log, "write_callback_esp", uc_reg_write(uc, UC_X86_REG_ESP, &sp))
            // 10.26: 500000 until then. A step in the racer list lays out the whole list and plays a sound for each item.
            // 10.61: no limit by default (guest_callback_limit above).
            && execute_guest_range(uc, probe, callback->address, CALLBACK_RETURN, guest_callback_limit)
            && !probe->mismatch && probe->stopped_import == 0
            && check(log, "read_callback_eip", uc_reg_read(uc, UC_X86_REG_EIP, &ip))
            && ip == CALLBACK_RETURN
            && check(log, "read_window_result", uc_reg_read(uc, UC_X86_REG_EAX, result));
        --probe->callback_depth;
        if (passed) {
            passed = check(log, "restore_window_context", uc_context_restore(uc, context));
        }
    }
    return check(log, "free_window_context", uc_context_free(context)) && passed;
}

#if VITA_GOG_RACE_PLAY
// 11.91: 0x48aa80 for a list of textures in one run of the emulator; each start of it costs 0.25 ms on the Vita. The stack holds one
// frame per texture, as its only caller (0x48e604) makes them: the return address, whose code takes the two arguments off the stack and
// returns, and the arguments. That return goes on with the next texture. The registers are always put back.
static bool load_course_textures(uc_engine *uc, void *owner, const CourseTexture *textures, unsigned count)
{
    enum { LOAD_TEXTURE = 0x48aa80, AFTER_LOAD = 0x48e609 };
    static const uint8_t after_load[] = {0x83, 0xc4, 0x08, 0xc3};  // add esp, 8; ret
    Probe *probe = owner;
    uint32_t frames[COURSE_TEXTURES_AT_ONCE][4], sp, ip = 0;
    uint8_t code[sizeof(after_load)];
    const uint32_t bytes = count * sizeof(*frames);
    uc_context *context = NULL;
    if (!count || count > COURSE_TEXTURES_AT_ONCE || probe->callback_depth >= 4
        || uc_mem_read(uc, AFTER_LOAD, code, sizeof(code)) != UC_ERR_OK || memcmp(code, after_load, sizeof(code))
        || uc_reg_read(uc, UC_X86_REG_ESP, &sp) != UC_ERR_OK || sp < STACK_BASE + bytes || sp > STACK_BASE + STACK_SIZE
        || !check(probe->log, "alloc_texture_context", uc_context_alloc(uc, &context))) return false;
    if (!check(probe->log, "save_texture_context", uc_context_save(uc, context))) {
        uc_context_free(context);
        return false;
    }
    for (unsigned i = 0; i < count; ++i) {
        frames[i][0] = AFTER_LOAD;
        frames[i][1] = textures[i].texture;
        frames[i][2] = textures[i].format;
        frames[i][3] = i + 1 < count ? LOAD_TEXTURE : CALLBACK_RETURN;
    }
    sp -= bytes;
    ++probe->callback_depth;
    const bool done = uc_mem_write(uc, sp, frames, bytes) == UC_ERR_OK && uc_reg_write(uc, UC_X86_REG_ESP, &sp) == UC_ERR_OK
        && execute_guest_range(uc, probe, LOAD_TEXTURE, CALLBACK_RETURN, 0) && probe->stopped_import == 0
        && uc_reg_read(uc, UC_X86_REG_EIP, &ip) == UC_ERR_OK && ip == CALLBACK_RETURN;
    --probe->callback_depth;
    const bool restored = check(probe->log, "restore_texture_context", uc_context_restore(uc, context));
    uc_context_free(context);
    return done && restored;
}
#endif

static bool send_window_message(uc_engine *uc, Probe *probe, uint32_t message, uint32_t wparam,
    uint32_t lparam, uint32_t *result)
{
    const Win32GuestCallback callback = {.address = probe->window.procedure, .count = 4,
        .args = {probe->window.handle, message, wparam, lparam}};
    fprintf(probe->log, "window_message=0x%04" PRIx32 " hwnd=0x%08" PRIx32 " procedure=0x%08" PRIx32 "\n",
        message, probe->window.handle, probe->window.procedure);
    if (!call_guest(uc, probe, &callback, result)) {
        return false;
    }
    fprintf(probe->log, "window_message_result=0x%08" PRIx32 "\n", *result);
    return true;
}

static bool complete_window_call(uc_engine *uc, Probe *probe, WindowContinuation *continuation)
{
    uint32_t response;
    switch (continuation->kind) {
    case WIN32_WINDOW_CREATE_CALLBACK:
        if (!send_window_message(uc, probe, WIN32_WM_NCCREATE, 0, WIN32_WINDOW_SCRATCH, &response)) {
            return false;
        }
        if (response != 0) {
            if (!send_window_message(uc, probe, WIN32_WM_CREATE, 0, WIN32_WINDOW_SCRATCH, &response)) {
                return false;
            }
            if (response != UINT32_MAX) {
                fprintf(probe->log, "window_created=0x%08" PRIx32 " size=%" PRId32 "x%" PRId32 "\n",
                    probe->window.handle, probe->window.width, probe->window.height);
                if (probe->window.wants_visible) {
                    probe->window.visible = true;
                    if (!send_window_message(uc, probe, WIN32_WM_SHOWWINDOW, 1, 0, &response)) {
                        return false;
                    }
                }
                break;
            }
        }
        probe->window.handle = 0;
        continuation->result = 0;
        break;
    case WIN32_WINDOW_SHOW_CALLBACK:
        if (!send_window_message(uc, probe, WIN32_WM_SHOWWINDOW, probe->window.visible, 0, &response)) {
            return false;
        }
        break;
    case WIN32_WINDOW_PAINT_CALLBACK:
        if (!send_window_message(uc, probe, WIN32_WM_PAINT, 0, 0, &response)) {
            return false;
        }
        break;
    case WIN32_WINDOW_KEY_CALLBACK:
        if (!send_window_message(uc, probe, WIN32_WM_KEYDOWN, probe->window.text_value, 1, &response)
            || !send_window_message(uc, probe, WIN32_WM_KEYUP, probe->window.text_value, UINT32_C(0xc0000001), &response)) return false;
        break;
    case WIN32_WINDOW_KEY_DOWN_CALLBACK:
        if (!send_window_message(uc, probe, WIN32_WM_KEYDOWN, probe->window.text_value, 1, &response)) return false;
        break;
    case WIN32_WINDOW_KEY_UP_CALLBACK:
        if (!send_window_message(uc, probe, WIN32_WM_KEYUP, probe->window.text_value, UINT32_C(0xc0000001), &response)) return false;
        break;
    case WIN32_WINDOW_TEXT_CALLBACK: {
        // swrUI_RunCallbacks(element, 0x49, 0, id), as the game itself does after Enter (0x4181a5).
        enum { RUN_CALLBACKS = 0x004151a0, SET_TEXT_ACTIVE = 0x49, ELEMENT_ID = 0x1c };
        uint32_t id = 0;
        uc_mem_read(uc, probe->window.text_value + ELEMENT_ID, &id, sizeof(id));
        const Win32GuestCallback release = {.address = RUN_CALLBACKS, .count = 4,
            .args = {probe->window.text_value, SET_TEXT_ACTIVE, 0, id}};
        if (!call_guest(uc, probe, &release, &response)) return false;
        break;
    }
    case WIN32_WINDOW_NO_CALLBACK: {
        Win32GuestCallback callback = continuation->generic;
        if (callback.address == 0) {
            return false;
        }
        unsigned repeats = callback.repeats == 0 ? 1 : callback.repeats;
        for (unsigned i = 0; i < repeats; ++i) {
            if (!call_guest(uc, probe, &callback, &response)) {
                return false;
            }
            fprintf(probe->log, "guest_callback=0x%08" PRIx32 " result=0x%08" PRIx32 "\n",
                callback.address, response);
            if (response == 0) {
                break;
            }
            callback.args[0] += callback.first_arg_stride;
        }
        break;
    }
    }
    FILE *log = probe->log;
    return check(log, "resume_window_esp", uc_reg_write(uc, UC_X86_REG_ESP, &continuation->guest_sp))
        && check(log, "resume_window_eax", uc_reg_write(uc, UC_X86_REG_EAX, &continuation->result));
}

#if VITA_GOG_RACE_TICK
static bool race_tick_bridge(uc_engine *uc, void *user, uint32_t start, uint32_t end)
{
    Probe *probe = user;
    // Unicorn compiles its stop at `end` into the translated instruction stream.
    // Reference frames can have cached a block starting at or crossing that address.
    const uint64_t stop = end;
#if VITA_GOG_RACE_PLAY
    if (!race_view_serial_original_bridge(uc, start)) return false;
    const FrameDomain before_bridge = account_domain(probe, ACCOUNT_BRIDGE);
    const bool stack_exposed = race_tick_expose_view_stack();
#endif
    const bool menu_shutdown = start == 0x004240d0;
    const size_t limit = menu_shutdown ? 20000000 : 0;
#if VITA_GOG_RACE_PLAY
    const uc_err invalidated = race_view_guest_invalidate(uc, stop - 1, stop + 1);
#else
    const uc_err invalidated = uc_ctl_remove_cache(uc, stop - 1, stop + 1);
#endif
#if VITA_GOG_RACE_PLAY
    const bool traced = race_tick_trace_bridge();
    if (traced) {
        uint32_t esp = 0, top[2] = {0};
        uc_reg_read(uc, UC_X86_REG_ESP, &esp);
        uc_mem_read(uc, esp, top, sizeof(top));
        fprintf(probe->log, "transition_bridge start=%08" PRIx32 " end=%08" PRIx32 " esp=%08" PRIx32 " top=%08" PRIx32
            " %08" PRIx32 " depth=%u\n", start, end, esp, top[0], top[1], guest_range_depth);
        fflush(probe->log);
        trace_guest_stops = 24;
    }
#endif
    const bool done = check(probe->log, "invalidate_race_tick_bridge_exit", invalidated)
        && execute_guest_range(uc, probe, start, end, limit)
        && probe->stopped_import == 0 && !probe->guest_menu_exited;
#if VITA_GOG_RACE_PLAY
    if (traced) {
        uint32_t pc = 0;
        uc_reg_read(uc, UC_X86_REG_EIP, &pc);
        fprintf(probe->log, "transition_bridge_done start=%08" PRIx32 " done=%u pc=%08" PRIx32 "\n", start, done, pc);
    }
#endif
#if VITA_GOG_RACE_PLAY
    race_tick_restore_view_stack(stack_exposed);
    account_domain(probe, before_bridge);
#endif
    return done;
}
#endif

#if VITA_GOG_RACE_LIST
#if VITA_GOG_RACE_PLAY
// The host calls every race frame makes outside the lists (09.84): critical section of the CRT, cursor, keyboard and pad state, and
// the depth buffer lock of the occlusion test. The same C as behind the emulator's thunks; entering and leaving the emulator cost
// about 0.2 ms for each of them. None of them calls back into the game.
bool race_tick_direct_host(uint32_t pc)
{
    enum { SURFACE_LOCK = WIN32_DRAW_THUNK_BASE + (WIN32_DIRECTDRAW_SURFACE4 * WIN32_DRAW_METHOD_SLOTS + 25) * WIN32_DRAW_THUNK_STRIDE,
        SURFACE_UNLOCK = WIN32_DRAW_THUNK_BASE + (WIN32_DIRECTDRAW_SURFACE4 * WIN32_DRAW_METHOD_SLOTS + 32) * WIN32_DRAW_THUNK_STRIDE };
    if (pc == import_address(ENTER_CRITICAL_SECTION) || pc == import_address(LEAVE_CRITICAL_SECTION)
        || pc == import_address(GET_CURSOR_POS) || pc == import_address(TIME_GET_TIME)
        || pc == SURFACE_LOCK || pc == SURFACE_UNLOCK) return true;
    const uint32_t offset = pc - WIN32_INPUT_THUNK_BASE;
    const unsigned method = offset / WIN32_INPUT_THUNK_STRIDE, slot = method % WIN32_INPUT_METHOD_SLOTS;
    // GetDeviceData of the keyboard buffer, GetDeviceState and Poll of the pad.
    return pc >= WIN32_INPUT_THUNK_BASE && offset % WIN32_INPUT_THUNK_STRIDE == 0
        && ((method / WIN32_INPUT_METHOD_SLOTS == 1 && slot == 10)
            || (method / WIN32_INPUT_METHOD_SLOTS == 2 && (slot == 9 || slot == 25)));
}

// 11.37: the calls of the loaders and the menus (texture and model loading of the workshop: 0.2 ms of emulator per call). The same C
// as behind the thunks (run_import, win32_draw_call); none of them calls back into the game.
RaceMenuHost race_tick_direct_menu_host(uint32_t pc)
{
    if (pc < IMPORT_BASE) return RACE_MENU_HOST_NONE;
    if (pc < IMPORT_BASE + IMPORT_COUNT * IMPORT_STRIDE) {
        if ((pc - IMPORT_BASE) % IMPORT_STRIDE) return RACE_MENU_HOST_NONE;
        switch ((pc - IMPORT_BASE) / IMPORT_STRIDE) {
        case READ_FILE: return RACE_MENU_HOST_FILE_READ;
        case HEAP_ALLOC: case HEAP_FREE: return RACE_MENU_HOST_HEAP;
        case CREATE_FILE: case SET_FILE_POINTER: case CLOSE_HANDLE: case GET_FILE_TYPE: return RACE_MENU_HOST_FILE;
        default: return RACE_MENU_HOST_NONE;
        }
    }
    const uint32_t offset = pc - WIN32_DRAW_THUNK_BASE;
    if (pc < WIN32_DRAW_THUNK_BASE || pc >= WIN32_INPUT_THUNK_BASE || offset % WIN32_DRAW_THUNK_STRIDE) return RACE_MENU_HOST_NONE;
    const unsigned method = offset / WIN32_DRAW_THUNK_STRIDE;
    const unsigned interface = method / WIN32_DRAW_METHOD_SLOTS, slot = method % WIN32_DRAW_METHOD_SLOTS;
    const bool draw = interface == WIN32_DIRECTDRAW_SURFACE4 ? slot <= 2 || slot == 25 || slot == 32  // QueryInterface … Release, Lock, Unlock
        : interface == WIN32_D3D_TEXTURE2 ? slot <= 2 || slot == 5                                      // … Load
        : interface == WIN32_D3D_DEVICE3 ? slot == 25                                                   // SetTransform
        : interface == WIN32_DIRECTDRAW4 && slot == 6;                                                  // CreateSurface
    return draw ? RACE_MENU_HOST_DRAW : RACE_MENU_HOST_NONE;
}

static bool direct_host_call(uc_engine *uc, Probe *probe, uint32_t pc, uint32_t sp, uint32_t *result, unsigned *argument_bytes)
{
    const bool input = pc >= WIN32_INPUT_THUNK_BASE;
    const unsigned id = (pc - IMPORT_BASE) / IMPORT_STRIDE;
    const unsigned method = (pc - WIN32_INPUT_THUNK_BASE) / WIN32_INPUT_THUNK_STRIDE;
    const unsigned interface = method / WIN32_INPUT_METHOD_SLOTS, slot = method % WIN32_INPUT_METHOD_SLOTS;
    const unsigned count = input ? win32_input_method_args(interface, slot) : imports[id].arg_count;
    uint32_t frame[1 + MAX_IMPORT_ARGS];
    const size_t bytes = (1 + count) * sizeof(*frame);
    if (!probe->inside_win_main || sp < STACK_BASE || sp > STACK_BASE + STACK_SIZE - bytes
        || uc_mem_read(uc, sp, frame, bytes) != UC_ERR_OK) return false;
    ++probe->reached;
    if (input) {
        Win32GuestCallback callback = {0};
        const uint64_t started = sceKernelGetProcessTimeWide();
        *result = win32_input_call(uc, &probe->input, interface, slot, frame + 1, &callback);
        probe->win32_host_us += sceKernelGetProcessTimeWide() - started;
        if (callback.address) probe->mismatch = true;
    } else {
        ++probe->import_calls[id];
        probe->log_import = false;
        if (window_exports[id].call != 0) {
            // As inspect_import: the cursor belongs to the window code (09.85 took the empty default, the menu pointer jumped to 0, 0).
            Win32WindowCallback callback;
            if (!win32_window_call(uc, &probe->window, window_exports[id].call, frame + 1, result, &callback)) return false;
            if (callback != WIN32_WINDOW_NO_CALLBACK) probe->mismatch = true;
        } else if (!run_import(uc, probe, id, frame + 1) || uc_reg_read(uc, UC_X86_REG_EAX, result) != UC_ERR_OK) return false;
    }
    *argument_bytes = count * sizeof(*frame);
    return true;
}
#endif

static bool race_tick_draw(uc_engine *uc, void *user, uint32_t pc, uint32_t sp,
    uint32_t *result, unsigned *argument_bytes)
{
#if VITA_GOG_RACE_PLAY
    const bool late_producer = race_tick_scene_tail_producer();
    if (late_producer && ((pc >= WIN32_AUDIO_THUNKS && pc < WIN32_AUDIO_THUNKS_END)
        || pc == import_address(TIME_GET_TIME))) return false;
    if (pc >= WIN32_AUDIO_THUNKS && pc < WIN32_AUDIO_THUNKS_END) {
        if (sp < STACK_BASE || sp > STACK_BASE + STACK_SIZE - 4) return false;
        const bool stack_exposed = race_tick_expose_view_stack();
        const bool completed = win32_audio_call(uc, pc, sp, result, argument_bytes);
        race_tick_restore_view_stack(stack_exposed);
        return completed;
    }
    if (pc == import_address(TIME_GET_TIME)) {
        Probe *probe = user;
        if (!probe->inside_win_main || sp < STACK_BASE || sp > STACK_BASE + STACK_SIZE - sizeof(uint32_t)) return false;
        note_guest_timer_call(probe);
        *result = guest_time_milliseconds();
        *argument_bytes = 0;
        return true;
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (!late_producer && (pc < WIN32_DRAW_THUNK_BASE || pc >= WIN32_INPUT_THUNK_BASE))
        return (race_tick_direct_host(pc) || (race_tick_menu_host_allowed() && race_tick_direct_menu_host(pc) != RACE_MENU_HOST_NONE))
            && direct_host_call(uc, user, pc, sp, result, argument_bytes);
#endif
    const uint32_t offset = pc - WIN32_DRAW_THUNK_BASE;
    const unsigned method = offset / WIN32_DRAW_THUNK_STRIDE;
    const unsigned interface = method / WIN32_DRAW_METHOD_SLOTS, slot = method % WIN32_DRAW_METHOD_SLOTS;
    if (offset % WIN32_DRAW_THUNK_STRIDE || interface >= WIN32_DRAW_INTERFACE_COUNT) return false;
    const bool list_method = interface == WIN32_D3D_DEVICE3 && (slot == 22 || slot == 29 || slot == 38 || slot == 40);
#if VITA_GOG_RACE_PLAY
    const bool view_method = (race_view_serial_direct_devices() || late_producer) && (
        (interface == WIN32_DIRECTDRAW_SURFACE4 && (slot == 25 || slot == 32))
        || (interface == WIN32_D3D_DEVICE3 && (slot == 9 || slot == 10 || slot == 12 || slot == 25 || slot == 26))
        || (interface == WIN32_D3D_VIEWPORT3 && (slot == 16 || slot == 17)));
    const bool host_method = !late_producer && (race_tick_direct_host(pc)
        || (race_tick_menu_host_allowed() && race_tick_direct_menu_host(pc) == RACE_MENU_HOST_DRAW));
#else
    const bool view_method = false, host_method = false;
#endif
    if (!list_method && !view_method && !host_method) return false;
    const unsigned count = win32_draw_method_args(interface, slot);
    uint32_t frame[1 + MAX_IMPORT_ARGS];
    const size_t bytes = (1 + count) * sizeof(frame[0]);
    if (sp < STACK_BASE || sp > STACK_BASE + STACK_SIZE - bytes) return false;
#if VITA_GOG_RACE_PLAY
    const void *private = race_tick_view_stack_at(sp, bytes);
    if (private) memcpy(frame, private, bytes);
    else if (late_producer) return false;
    else
#endif
    if (uc_mem_read(uc, sp, frame, bytes) != UC_ERR_OK) return false;
    Probe *probe = user;
    Win32GuestCallback callback = {0};
    const uint64_t start = sceKernelGetProcessTimeWide();
#if VITA_GOG_RACE_PLAY
    const unsigned boonta_before = probe->draw.drawn_batches;
#endif
    *result = win32_draw_call(uc, &probe->draw, interface, slot, frame[0], frame + 1, &callback);
#if VITA_GOG_RACE_PLAY
    if (late_producer) {
        *argument_bytes = count * sizeof(uint32_t);
        return !callback.address && !(*result & UINT32_C(0x80000000));
    }
    if (view_method) race_view_serial_note_device(interface, slot);
    if (interface == WIN32_D3D_DEVICE3 && slot == 29 && race_drive_boonta_world() != BOONTA_WORLD_OFF) {
        boonta_count_world_draw(uc, &probe->draw, sp, frame, boonta_before);
    }
#endif
    probe->graphics_host_us += sceKernelGetProcessTimeWide() - start;
    const unsigned calls = ++probe->draw_method_calls[interface][slot];
    const bool failed = (*result & UINT32_C(0x80000000)) != 0;
    probe->draw_method_errors += failed;
    ++probe->reached;
    if (calls <= 6 || (failed && probe->draw_method_errors <= 12)) {
        fprintf(probe->log, "com_arm=%s::%s result=0x%08" PRIx32 " return=0x%08" PRIx32 "\n",
            win32_draw_interface_name(interface), win32_draw_method_name(interface, slot), *result, frame[0]);
    }
    // Each admitted method is synchronous and has no guest callback.
    *argument_bytes = count * sizeof(frame[0]);
    return true;
}
#endif

#if VITA_GOG_RACE_PLAY
static struct {
    Win32Device3 devices[WIN32_D3D_DEVICE_COUNT];
    Win32Viewport viewports[WIN32_D3D_VIEWPORT_COUNT];
} boonta_graphics[8];
static unsigned boonta_graphics_count;

static bool boonta_flush_lists(uc_engine *uc, Probe *probe)
{
    uint32_t result;
    const Win32GuestCallback opaque = {.address = 0x0048dce0}, alpha = {.address = 0x0048dd80};
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    face_list_outer_tail(true);
#endif
    const bool okay = call_guest(uc, probe, &opaque, &result) && call_guest(uc, probe, &alpha, &result);
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    face_list_outer_tail(false);
#endif
    return okay;
}

static bool prepare_replayed_race_view(uc_engine *uc, Probe *probe)
{
    uint32_t resume;
    return win32_draw_boonta_begin(&probe->draw)
        && race_tick_run(RACE_REGION_HUD, race_tick_bridge, race_tick_draw, probe, &resume)
        && boonta_flush_lists(uc, probe);
}

static bool run_boonta_replay(uc_engine *uc, Probe *probe)
{
    const unsigned frames = boonta_replay_frames();
    if (!frames || frames != boonta_graphics_count) {
        fprintf(probe->log, "boonta_replay_error=incomplete_record frames=%u graphics=%u\n", frames, boonta_graphics_count);
        return false;
    }
    const unsigned textures = probe->draw.loaded_textures, files = probe->import_calls[READ_FILE];
    const bool sector = race_drive_boonta_sector_replay();
    const bool coarse_track_compare = race_drive_coarse_track_replay();
    const bool distance_compare = race_drive_distance_replay();
    const bool cpu2_compare = race_drive_cpu2_replay();
#if VITA_GOG_WORLD_CULL
    const bool player_compare = world_renderer_replay_player_requested();
    const bool pod_effects_compare = race_drive_pod_effects_replay();
    const bool scene_path_compare = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/world-scene-image-probe.txt") >= 0;
    const bool scene_path_skip = scene_path_compare
        && sceIoRemove("ux0:/data/SW_RACER/world-scene-skip-draw-probe.txt") >= 0;
    const bool scene_path_normal = scene_path_compare && gog_benchmark_play_defaults
        && sceIoRemove("ux0:/data/SW_RACER/world-scene-normal-image-probe.txt") >= 0;
    const bool scene_path_single = scene_path_normal
        && sceIoRemove("ux0:/data/SW_RACER/world-scene-image-13.txt") >= 0;
    const bool scene_path_compose = scene_path_single && scene_path_skip
        && sceIoRemove("ux0:/data/SW_RACER/world-scene-compose-probe.txt") >= 0;
    const bool paired = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/world-scene-paired.txt") >= 0;
    const bool pair_world_origin = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/boonta-replay-world-origin.txt") >= 0;
#else
    const bool paired = false, player_compare = false, pair_world_origin = false, pod_effects_compare = false, scene_path_compare = false, scene_path_skip = false;
    const bool scene_path_single = false, scene_path_compose = false;
#endif
#if VITA_GOG_MESH_GROUP_WORKER && VITA_GOG_WORLD_CULL
    const bool pair_pod_geometry = gog_isolated_saves && mesh_group_race_requested()
        && sceIoRemove("ux0:/data/SW_RACER/mesh-race-paired.txt") >= 0;
#else
    const bool pair_pod_geometry = false;
#endif
    const bool pair_ordered_pod = gog_isolated_saves && race_drive_native_models()
        && sceIoRemove("ux0:/data/SW_RACER/boonta-replay-ordered-pod.txt") >= 0;
    const bool pair_lean_pod = pair_ordered_pod && static_track_model_lean_requested();
    const bool scene_cost_compare = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/scene-cost-replay.txt") >= 0;
#if VITA_GOG_WORLD_CULL
    const bool leaf_compare = scene_cost_compare
        && sceIoRemove("ux0:/data/SW_RACER/scene-cost-leaf.txt") >= 0;
    const bool shadow_compare = scene_cost_compare
        && sceIoRemove("ux0:/data/SW_RACER/scene-cost-shadow.txt") >= 0;
#else
    const bool leaf_compare = false, shadow_compare = false;
#endif
    const bool list_compare = scene_cost_compare && render_thread_list_worker_available()
        && sceIoRemove("ux0:/data/SW_RACER/scene-cost-list.txt") >= 0;
    if (list_compare) render_thread_note_driving(true);
    const bool compare_view = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-view-replay.txt") >= 0;
    const bool compare_pod_hierarchy = gog_isolated_saves && render_thread_pod_hierarchy_enabled()
        && sceIoRemove("ux0:/data/SW_RACER/render-pod-hierarchy-replay.txt") >= 0;
    if (compare_pod_hierarchy) render_thread_note_driving(true);
#if VITA_GOG_WORLD_CULL
    const bool compare_scene_branch = gog_isolated_saves && race_tick_scene_branch_enabled()
        && sceIoRemove("ux0:/data/SW_RACER/scene-branch-replay.txt") >= 0;
#else
    const bool compare_scene_branch = false;
#endif
    const bool compare_scene_arena = race_tick_scene_arena_compare();
    const unsigned last_pass = compare_scene_arena ? 6
        : compare_view || compare_pod_hierarchy || compare_scene_branch ? 5 : scene_cost_compare
        ? (leaf_compare && shadow_compare ? 9 : shadow_compare || leaf_compare || list_compare ? 6 : 4) : scene_path_compare ? (scene_path_compose ? 10 : scene_path_skip ? 9 : 8) : pod_effects_compare ? 7 : pair_lean_pod || pair_world_origin ? 6 : (pair_ordered_pod || pair_pod_geometry) ? 5
        : player_compare ? 9 : paired ? 7 : cpu2_compare ? 7 : (sector || coarse_track_compare || distance_compare) ? 5 : 4;
    fprintf(probe->log, "boonta_replay_started frames=%u warm_passes=1 measured_passes=3 image_passes=%u\n",
        frames, scene_cost_compare ? last_pass - 4 : last_pass - 3);
    race_tick_boonta_draw_counter(&probe->draw.drawn_batches);
    if (scene_path_single) fputs("boonta_replay_focus frame=13\n", probe->log);
    for (unsigned pass = 0; pass <= last_pass; ++pass) {
        if (compare_pod_hierarchy) {
            render_thread_pod_hierarchy_replay(pass == 5);
            if (pass >= 4) fprintf(probe->log, "pod_hierarchy_replay pass=%u path=%s restored_camera=1\n",
                pass, pass == 4 ? "A" : "C");
        }
#if VITA_GOG_WORLD_CULL
        if (compare_scene_arena) race_tick_scene_arena_replay(pass >= 4 ? pass - 3 : 0);
        if (compare_scene_branch) {
            race_tick_scene_branch_replay(pass != 4);
            if (pass >= 4) fprintf(probe->log, "scene_branch_replay pass=%u path=%s restored_camera=1\n",
                pass, pass == 4 ? "A" : "native");
        }
#endif
        if (compare_view && pass >= 4)
            fprintf(probe->log, "race_view_replay pass=%u path=%s restored_camera=1\n",
                pass, pass == 4 ? "A" : "B");
        if (pair_ordered_pod && pass >= 4) {
            race_tick_boonta_replay_pod(pass == 4);
            static_track_model_replay_reference(pair_lean_pod && pass == 5);
            fprintf(probe->log, "boonta_replay_ordered_pod=%s restored_camera=1\n",
                pass == 4 ? "reference" : pass == 5 ? "ordered" : "lean");
        }
#if VITA_GOG_WORLD_CULL
        if (scene_cost_compare) {
            if (pass == 0) world_renderer_replay_scene_path(WORLD_SCENE_REPLAY_NORMAL);
            if (leaf_compare) world_renderer_replay_pod_leaf_batch(pass == 2 || pass == 3 || pass == 6);
            if (shadow_compare && leaf_compare && pass >= 7) {
                static const WorldPodEffectsReplay effects[] = {WORLD_POD_EFFECTS_ORIGINAL_PLAYER,
                    WORLD_POD_EFFECTS_HIDE_SHADOW, WORLD_POD_EFFECTS_ORIGINAL_COCKPIT};
                world_renderer_replay_pod_effects(effects[pass - 7]);
            } else if (shadow_compare && !leaf_compare && pass >= 5) {
                world_renderer_replay_pod_effects(pass == 5 ? WORLD_POD_EFFECTS_ORIGINAL_PLAYER : WORLD_POD_EFFECTS_CURRENT);
            }
        } else if (scene_path_compare && pass >= 4) {
            static const unsigned paths[] = {1, 2, 4, 3, 5, 1};
            unsigned path = pass == 10 ? WORLD_SCENE_REPLAY_SUPPRESS_TRACK_DRAW
                : pass == 8 && !scene_path_skip ? 1 : paths[pass - 4];
            if (path == 1 && scene_path_normal) path = WORLD_SCENE_REPLAY_NORMAL;
            world_renderer_replay_scene_path(path);
            fprintf(probe->log, "scene_path_image pass=%u path=%u restored_camera=1\n", pass, path);
        } else if (pod_effects_compare && pass >= 4) {
            static const WorldPodEffectsReplay modes[] = {WORLD_POD_EFFECTS_ORIGINAL_PLAYER,
                WORLD_POD_EFFECTS_0649, WORLD_POD_EFFECTS_CURRENT, WORLD_POD_EFFECTS_HIDE_EXHAUST};
            static const char *const names[] = {"original_player", "0649", "current", "hidden_exhaust"};
            world_renderer_replay_pod_effects(modes[pass - 4]);
            race_drive_replay_world_clip(true, false);
            fprintf(probe->log, "boonta_pod_effects_draw=%s restored_camera=1\n", names[pass - 4]);
        } else if (cpu2_compare) {
            world_renderer_replay_cpu2(pass != 4);
            world_renderer_replay_cpu2_order(pass == 6, pass == 7);
            race_drive_replay_world_clip(pass >= 4, false);
            const char *path = pass == 4 ? "original" : pass == 5 ? "worker"
                : pass == 6 ? "worker_early" : "worker_two_sided";
            if (pass >= 4) fprintf(probe->log, "boonta_cpu2_draw=%s restored_camera=1\n", path);
        } else if (distance_compare && pass >= 4) {
            race_drive_replay_distance(pass == 4 ? 0.40f : 0.70f);
            fprintf(probe->log, "boonta_distance_draw=%s restored_camera=1\n", pass == 4 ? "short" : "medium");
        } else if (coarse_track_compare) {
            world_renderer_replay_legacy_track(pass == 4);
            if (pass >= 4) fprintf(probe->log, "boonta_missing_track_draw=%s restored_camera=1\n",
                pass == 4 ? "legacy" : "original");
        } else if (pair_ordered_pod) {
            world_renderer_replay_terrain(WORLD_REPLAY_0572);
        } else if (pair_pod_geometry && pass >= 4) {
#if VITA_GOG_MESH_GROUP_WORKER
            world_renderer_replay_terrain(WORLD_REPLAY_CATALOG);
            mesh_face_batch_present(false);
            mesh_group_race_replay(pass == 5);
            fprintf(probe->log, "boonta_replay_pod_geometry=%s restored_camera=1\n", pass == 4 ? "serial" : "worker");
#endif
        } else if (pair_world_origin && pass >= 4) {
            world_renderer_replay_terrain(pass == 4 ? WORLD_REPLAY_0572 : WORLD_REPLAY_REFERENCE);
            race_drive_replay_world_clip(true, pass == 6);
            fprintf(probe->log, "boonta_replay_world_origin=%s restored_camera=1\n",
                pass == 4 ? "mixed_short" : pass == 5 ? "original_short" : "original_guest_clip");
        } else if (player_compare && pass >= 4) {
            world_renderer_replay_terrain(WORLD_REPLAY_0572);
            // Partition the 48 player draw attempts recorded at the fixed Boonta start.
            static const unsigned selection[][2] = {{0, 0}, {0, UINT32_MAX}, {0, 40}, {40, 48}, {40, 44}, {44, 48}};
            const unsigned *range = selection[pass - 4];
            world_renderer_replay_player(range[0], range[1]);
            fprintf(probe->log, "boonta_replay_player=%s restored_camera=1 first=%u limit=%u\n",
                pass == 4 ? "legacy" : pass == 5 ? "retained" : "subset", range[0], range[1]);
        } else if (paired && pass >= 4) {
            static const WorldTerrainReplay comparison[] = {WORLD_REPLAY_0572, WORLD_REPLAY_CATALOG,
                WORLD_REPLAY_CATALOG_GXM, WORLD_REPLAY_CATALOG_OCCLUSION};
            static const char *const names[] = {"reference_0572", "catalog", "catalog_gxm", "catalog_occlusion"};
            world_renderer_replay_terrain(comparison[pass - 4]);
            fprintf(probe->log, "boonta_sector_replay_draw=%s restored_camera=1\n", names[pass - 4]);
        } else if (sector && pass == 4) {
            world_renderer_replay_terrain(WORLD_REPLAY_REFERENCE);
            fputs("boonta_sector_replay_draw=reference restored_camera=1\n", probe->log);
        } else if (sector && pass == 5) {
            world_renderer_replay_terrain(WORLD_REPLAY_GPU_FAR_CLIP);
            fputs("boonta_sector_replay_draw=gpu_far_clip restored_camera=1\n", probe->log);
        }
#endif
        if (scene_cost_compare) {
            const bool candidate = pass == 2 || pass == 3;
            if (list_compare) render_thread_list_worker_enable(candidate || pass == 6);
            race_tick_scene_cost_probe(pass < 5, candidate && !leaf_compare && !list_compare);
            const char *arm = list_compare ? (candidate || pass == 6 ? "list_cpu2" : "normal") : pass == 7 ? "original_player" : pass == 8 ? "hide_player_shadow"
                : pass == 9 ? "original_cockpit"
                : leaf_compare ? (candidate || pass == 6 ? "leaf" : "normal")
                : candidate ? "skip" : pass == 5 ? "original_player" : pass == 6 ? "normal_player" : "normal";
            fprintf(probe->log, "scene_cost_replay pass=%u arm=%s measured=%u\n", pass, arm, pass > 0 && pass < 5);
        }
        if (!win32_draw_boonta_texture_pass(&probe->draw, pass)) return false;
        for (unsigned i = 0; i < frames; ++i) {
            if (!pair_ordered_pod && !pair_world_origin && player_compare && pass >= 4 && i > 0) break;
            const unsigned frame = boonta_replay_frame(i);
            if ((compare_view || compare_pod_hierarchy || compare_scene_branch || compare_scene_arena) && pass >= 4 && frame != 13 && frame != 15) continue;
            if (scene_path_single && frame != 13) continue;
            if (scene_cost_compare && pass >= 5 && frame != (list_compare ? boonta_replay_frame(0) + 4 : 13))
                continue;
            const bool image_pass = scene_cost_compare ? pass >= 5 : pass >= 4;
            const unsigned capture = image_pass ? boonta_replay_reference_image(frame) + (pass - 3) * 1000 : 0;
            const uint64_t handoff_started = sceKernelGetSystemTimeWide();
            if (!boonta_replay_restore(uc, i)) return false;
            memcpy(probe->draw.d3d_devices, boonta_graphics[i].devices, sizeof(boonta_graphics[i].devices));
            memcpy(probe->draw.viewports, boonta_graphics[i].viewports, sizeof(boonta_graphics[i].viewports));
            race_tick_present(true, frame + 8);
            race_tick_boonta_replay_frame(frame);
            if (pair_ordered_pod) static_track_model_audit(capture);
            const uint64_t handoff_us = sceKernelGetSystemTimeWide() - handoff_started;
            const unsigned before_draws = probe->draw.drawn_batches, before_world = probe->draw.boonta_world_draws;
            const unsigned before_hud = probe->draw.boonta_hud_draws, before_mixed = probe->draw.boonta_mixed_draws;
            const uint64_t began = sceKernelGetSystemTimeWide();
            const bool prepared = compare_view && pass == 5 ? race_view_serial_replay(frame)
                : prepare_replayed_race_view(uc, probe);
            if (!prepared || !win32_draw_boonta_present(&probe->draw, capture)) {
                fprintf(probe->log, "boonta_replay_error=draw frame=%u pass=%u\n", frame, pass);
                return false;
            }
            const unsigned world = probe->draw.boonta_world_draws - before_world;
            const unsigned hud = probe->draw.boonta_hud_draws - before_hud;
            const unsigned mixed = probe->draw.boonta_mixed_draws - before_mixed;
            fprintf(probe->log, "boonta_replay_frame=%u pass=%u measured=%u elapsed_us=%" PRIu64
                " handoff_us=%" PRIu64 " world_draws=%u hud_draws=%u mixed_draws=%u unclassified_draws=%u swap=%u\n",
                frame, pass, pass >= 1 && pass <= (scene_cost_compare ? 4u : 3u),
                sceKernelGetSystemTimeWide() - began, handoff_us, world, hud, mixed,
                probe->draw.drawn_batches - before_draws + mixed - world - hud, gpu_timing_input_frame());
#if VITA_GOG_MESH_GROUP_WORKER && VITA_GOG_WORLD_CULL
            if (pair_pod_geometry && pass >= 4) mesh_face_batch_present(false);
#endif
            if (pair_ordered_pod) {
                static_track_model_audit(0);
                static_track_report(probe->log);
            }
        }
        win32_draw_boonta_texture_report(&probe->draw, pass);
    }
    race_tick_boonta_replay_frame(0);
    if (compare_pod_hierarchy) {
        render_thread_pod_hierarchy_replay(true);
        render_thread_note_driving(false);
    }
#if VITA_GOG_WORLD_CULL
    if (compare_scene_branch) race_tick_scene_branch_replay(true);
    if (compare_scene_arena) race_tick_scene_arena_replay(0);
#endif
    if (scene_cost_compare) race_tick_scene_cost_probe(false, false);
    if (list_compare) {
        render_thread_list_worker_enable(false);
        render_thread_note_driving(false);
    }
    if (pair_ordered_pod) {
        race_tick_boonta_replay_pod(false);
        static_track_model_replay_reference(false);
    }
#if VITA_GOG_WORLD_CULL
    if (scene_path_compare || scene_cost_compare) world_renderer_replay_scene_path(0);
    if (pod_effects_compare) world_renderer_replay_pod_effects(WORLD_POD_EFFECTS_CURRENT);
    if (coarse_track_compare) world_renderer_replay_legacy_track(false);
    if (distance_compare) race_drive_replay_distance(0);
    if (cpu2_compare) world_renderer_replay_cpu2_order(false, false);
    if (pair_world_origin || cpu2_compare || pod_effects_compare) race_drive_replay_world_clip(false, false);
    if (sector || paired || player_compare || pair_pod_geometry || pair_ordered_pod || pair_world_origin)
        world_renderer_replay_terrain(WORLD_REPLAY_DEFAULT);
#if VITA_GOG_MESH_GROUP_WORKER
    if (pair_pod_geometry) mesh_group_race_replay(true);
#endif
    if (player_compare) world_renderer_replay_player(0, 0);
#endif
    fprintf(probe->log, "boonta_replay_resources textures_ready=%u new_textures=%u file_reads=%u\n", textures,
        probe->draw.loaded_textures - textures, probe->import_calls[READ_FILE] - files);
    fputs("boonta_replay_result=complete\n", probe->log);
    return true;
}
#endif

static bool execute_guest_range_inner(uc_engine *uc, Probe *probe, uint32_t next, uint32_t until, size_t limit);

static bool execute_guest_range(uc_engine *uc, Probe *probe, uint32_t next, uint32_t until, size_t limit)
{
    ++guest_range_depth;
    const bool done = execute_guest_range_inner(uc, probe, next, until, limit);
    --guest_range_depth;
    return done;
}

static bool execute_guest_range_inner(uc_engine *uc, Probe *probe, uint32_t next, uint32_t until, size_t limit)
{
    if (until == 0) {
        probe->guest_started = sceKernelGetProcessTimeWide();
        probe->guest_last_report = probe->guest_started;
#if VITA_GOG_AUTO_MENU_TEST
#if VITA_GOG_RACE_PLAY
        if (race_drive_benchmark()) {
#endif
        probe->input.menu_test_started = probe->guest_started;
        fputs("race_menu_test=automatic_confirm\n", probe->log);
#if VITA_GOG_RACE_PLAY
        }
#endif
#endif
        probe->jit_last_sample = unicorn_vita_profile;
        probe->win32_last_sample_us = probe->win32_host_us;
    }
    for (unsigned continuations = 0; continuations < 64; ++continuations) {
#if VITA_GOG_RACE_PLAY
        const bool in_bridge = probe->lap_account && probe->lap_account->current == ACCOUNT_BRIDGE;
        const FrameDomain before_guest = account_domain(probe, in_bridge ? ACCOUNT_BRIDGE : ACCOUNT_GUEST);
#endif
#if VITA_GOG_RACE_PLAY
        const uint32_t outside_before = race_tick_outside_phase(RACE_OUTSIDE_GUEST);
        uc_err result = UC_ERR_OK;
#if VITA_GOG_FRAME_GAP
        // 11.41: the code of a race picture between the regions runs translated; what comes back looks as after the emulator.
        const FrameGapResult gap = until || guest_range_depth != 1 ? FRAME_GAP_NONE
            : frame_gap_run(uc, &next, &probe->input.race_active, race_tick_draw, probe);
        if (gap == FRAME_GAP_FAILED) {
            race_tick_outside_phase(outside_before);
            return false;
        }
        if (gap == FRAME_GAP_NONE)
#endif
        {
            unicorn_ledger_begin(!until ? LEDGER_MAIN : until == CALLBACK_RETURN ? LEDGER_CALLBACK : LEDGER_BRIDGE,
                until && until != CALLBACK_RETURN ? race_tick_region_now() : 0, next);
            result = race_view_guest_execute(uc, next, until, limit);
            unicorn_ledger_end();
        }
        // Unicorn removes the translated stop at `until` itself, by the byte before it; that byte is on another page here (11.43).
        if (until && !(until & 0xfff)) race_view_guest_invalidate(uc, until, (uint64_t)until + 1);
        race_tick_outside_phase(outside_before);
#else
        const uc_err result = uc_emu_start(uc, next, until, 0, limit);
#endif
#if VITA_GOG_RACE_PLAY
        account_domain(probe, before_guest);
        if (trace_guest_stops && until) {
            --trace_guest_stops;
            uint32_t stopped = 0;
            uc_reg_read(uc, UC_X86_REG_EIP, &stopped);
            fprintf(probe->log, "transition_stop until=%08" PRIx32 " pc=%08" PRIx32 " result=%d import=%u depth=%u\n",
                until, stopped, (int)result, (unsigned)probe->stopped_import, guest_range_depth);
            fflush(probe->log);
        }
#endif
        if (probe->guest_menu_exited) return until == 0 && result == UC_ERR_OK;
#if VITA_GOG_RACE_PLAY
        if (!until && race_view_serial_pending()) {
            if (result != UC_ERR_OK || probe->mismatch || !race_view_serial_run(&next)) return false;
            continuations = 0;
            continue;
        }
#endif

#if VITA_GOG_RACE_TICK
        const RaceRegion region = race_tick_pending();
        if (region != RACE_REGION_NONE) {
#if VITA_GOG_RACE_PLAY
            const bool outer_stop = region == RACE_REGION_OUTER_OPAQUE && result == UC_ERR_OK && !probe->mismatch;
            const RaceSceneOuterStatus outer_scene = outer_stop
                ? race_tick_scene_outer_status() : RACE_SCENE_OUTER_NONE;
            if (outer_stop && outer_scene != RACE_SCENE_OUTER_ORIGINAL && outer_scene != RACE_SCENE_OUTER_FAILED
                && race_tick_scene_skip_outer(&next)) {
                continuations = 0;
                continue;
            }
            if (outer_scene == RACE_SCENE_OUTER_PRIVATE || outer_scene == RACE_SCENE_OUTER_FAILED) {
                join_parallel_scene(probe);
                return false;
            }
            if (region == RACE_REGION_TICK && race_view_serial_active()) {
                fputs("race_view_serial_error=next_tick_before_handoff\n", probe->log);
                return false;
            }
            if (race_tick_scene_tail_running() && !race_tick_scene_overlaps(region)
                && !join_parallel_scene(probe)) return false;
            if (outer_scene == RACE_SCENE_OUTER_ORIGINAL) win32_draw_deferred_flip_end(&probe->draw);
#endif
#if VITA_GOG_RACE_LIST
            RaceTickDraw draw = race_tick_draw;
#else
            RaceTickDraw draw = NULL;
#endif
#if VITA_GOG_RACE_PLAY
            if (region == RACE_REGION_OUTER_OPAQUE && outer_scene != RACE_SCENE_OUTER_ORIGINAL
                && race_tick_scene_tail_requested()) {
                if (win32_draw_deferred_flip_begin(uc, &probe->draw)) {
                    if (race_tick_scene_tail_begin(race_tick_bridge, draw, probe, &next)) {
                        win32_draw_deferred_flip_commit(&probe->draw);
                        if (race_tick_scene_tail_serial() && !race_tick_scene_tail_join()) {
                            win32_draw_deferred_flip_end(&probe->draw);
                            return false;
                        }
                        continuations = 0;
                        continue;
                    }
                    win32_draw_deferred_flip_end(&probe->draw);
                }
                race_tick_scene_tail_fallback();
            }
#endif
#if VITA_GOG_RACE_PLAY
            // Point 11, stage B: CPU2 builds the whole picture, the game goes on behind the viewport call.
            if (region == RACE_REGION_HUD && race_tick_image_wanted() && win32_draw_deferred_flip_begin(uc, &probe->draw)) {
                if (race_tick_image_begin(race_tick_bridge, draw, probe, &next)) {
                    win32_draw_deferred_flip_commit(&probe->draw);
                    if (race_tick_scene_tail_serial() && !race_tick_scene_tail_join()) return false;
                    race_drive_hud_finished();
                    continuations = 0;
                    continue;
                }
                win32_draw_deferred_flip_end(&probe->draw);
            }
#endif
#if VITA_GOG_RACE_PLAY
            const FrameDomain native = region == RACE_REGION_TICK ? ACCOUNT_TICK
                : region == RACE_REGION_LIST ? ACCOUNT_LIST
                : region == RACE_REGION_MENU_ANIMATION || region == RACE_REGION_MENU_PRELUDE
                    || region == RACE_REGION_MENU_TREE ? ACCOUNT_ANIMATION : ACCOUNT_VIEWPORT;
            const FrameDomain before_native = account_domain(probe, native);
#endif
#if VITA_GOG_MESH_GROUP_WORKER
            const MeshTracePhase trace_phase = region == RACE_REGION_TICK ? MESH_TRACE_TICK
                : region == RACE_REGION_LIST ? MESH_TRACE_LIST : MESH_TRACE_HUD;
            mesh_group_trace(trace_phase, true);
#endif
#if VITA_GOG_RACE_PLAY
            if (region == RACE_REGION_TICK) {
                race_view_serial_trace_tick(uc, true);
                scene_tick_probe_tick(true);
                render_thread_tick(true);
                if (!race_tick_scene_world_tick(true)) world_renderer_tick(true);
            }
            if (region == RACE_REGION_HUD
                && (race_drive_boonta_world() != BOONTA_WORLD_OFF || race_tick_scene_cost_active())) {
                race_tick_boonta_draw_counter(&probe->draw.drawn_batches);
            }
            const unsigned boonta_frame = region == RACE_REGION_HUD ? race_tick_boonta_frame() : 0;
            const bool boonta_record = boonta_replay_selected(boonta_frame);
            if (boonta_record) {
                if (boonta_graphics_count >= sizeof(boonta_graphics) / sizeof(*boonta_graphics)
                    || !boonta_replay_before(uc, boonta_frame)) {
                    fputs("boonta_record_error=before_viewport\n", probe->log);
                    return false;
                }
                memcpy(boonta_graphics[boonta_graphics_count].devices, probe->draw.d3d_devices, sizeof(probe->draw.d3d_devices));
                memcpy(boonta_graphics[boonta_graphics_count++].viewports, probe->draw.viewports, sizeof(probe->draw.viewports));
            }
#endif
#if VITA_GOG_RACE_PLAY
            if (region == RACE_REGION_HUD) write_set_begin(WRITE_SET_SCENE, race_tick_boonta_frame());
            else if (region == RACE_REGION_MENU_PRELUDE) write_set_begin(WRITE_SET_TICK, race_tick_boonta_frame());
#endif
            const bool native_done = check(probe->log, "stop_for_race_tick", result) && !probe->mismatch
                && race_tick_run(region, race_tick_bridge, draw, probe, &next);
#if VITA_GOG_RACE_PLAY
            if (region == RACE_REGION_HUD) write_set_begin(WRITE_SET_LISTS, race_tick_boonta_frame());
#endif
#if VITA_GOG_RACE_PLAY
            if (region == RACE_REGION_TICK) {
                race_view_serial_trace_tick(uc, false);
                render_thread_tick(false);
                if (!race_tick_scene_world_tick(false)) world_renderer_tick(false);
                scene_tick_probe_tick(false);
            }
#endif
#if VITA_GOG_MESH_GROUP_WORKER
            mesh_group_trace(trace_phase, false);
#endif
#if VITA_GOG_RACE_PLAY
            account_domain(probe, before_native);
#endif
            if (probe->guest_menu_exited) return until == 0 && !probe->mismatch;
            if (!native_done) return false;
#if VITA_GOG_RACE_PLAY
            if (region == RACE_REGION_LOAD && race_tick_course_built()) {
                course_textures_load(uc, &probe->draw, load_course_textures, probe, race_drive_load_count());
                if (probe->mismatch) return false;
                if (probe->stopped_import != 0) return true;  // as below: the game asked for something the port does not have
            }
            if (region == RACE_REGION_HUD && race_tick_scene_hud_pending()) {
                const bool deferred = win32_draw_deferred_flip_begin(uc, &probe->draw);
                if (deferred && race_tick_scene_tail_begin(race_tick_bridge, draw, probe, &next)) {
                    win32_draw_deferred_flip_commit(&probe->draw);
                    if (race_tick_scene_tail_serial() && !race_tick_scene_tail_join()) {
                        win32_draw_deferred_flip_end(&probe->draw);
                        return false;
                    }
                } else {
                    if (deferred) win32_draw_deferred_flip_end(&probe->draw);
                    race_tick_scene_tail_fallback();
                    if (!race_tick_scene_resume_view(race_tick_bridge, draw, probe, &next)) return false;
                }
            }
            if (boonta_record) {
                if (!boonta_replay_after(uc, boonta_frame)) {
                    fputs("boonta_record_error=after_viewport\n", probe->log);
                    return false;
                }
                // Image copies for the effect comparison are produced after the live sequence.
                if (!race_drive_pod_effects_replay())
                    probe->draw.boonta_capture = boonta_replay_reference_image(boonta_frame);
            }
#endif
#if VITA_GOG_RACE_SCENE
            if (region == RACE_REGION_SCENE) {
                race_drive_scene_finished();
            }
#endif
#if VITA_GOG_RACE_HUD
            if (region == RACE_REGION_HUD) {
                race_drive_hud_finished();
            }
#endif
#if VITA_GOG_RACE_LIST
            if (region == RACE_REGION_LIST) {
                race_drive_list_phase(false);
            }
#endif
            continuations = 0;
            continue;
        }
#endif
        if (!check(probe->log, "execute_guest_range", result) || probe->mismatch) {
            return false;
        }
#if VITA_GOG_RACE_PLAY
        if (until == 0 && race_drive_headless_done()) return true;
#endif
        if (probe->stopped_import != 0) {
            return true;
        }
        if (!pending_guest_call(probe)) {
            uint32_t ip;
            if (!check(probe->log, "read_range_eip", uc_reg_read(uc, UC_X86_REG_EIP, &ip))) {
                return false;
            }
            if (until == 0) {
                fprintf(probe->log, "error=guest_ended ip=0x%08" PRIx32 "\n", ip);
            }
#if VITA_GOG_RACE_LIST
            if (race_tick_list_pack_stopped(ip)) {
                return true;
            }
#endif
#if VITA_GOG_RACE_PLAY
            if (until && race_view_serial_boundary(ip)) return true;
#endif
            return until != 0 && ip == until;
        }
        WindowContinuation continuation = probe->window_continuation;
        probe->window_continuation = (WindowContinuation){0};
        if (!complete_window_call(uc, probe, &continuation)) {
            return probe->stopped_import != 0 && !probe->mismatch;
        }
        next = continuation.guest_pc;
#if VITA_GOG_RACE_PLAY
        // Refills are separated by a rendered frame and forward audio progress.
        if (until == 0 && continuation.generic.address == WIN32_AUDIO_STREAM_PUMP) {
            continuations = 0;
        }
#endif
    }
    fputs("error=guest_execution_limit\n", probe->log);
    return false;
}

bool run_gog_start(FILE *exe, FILE *log, const char *executable_path)
{
#if VITA_GOG_RACE_PLAY
    if (gog_isolated_saves && !gpu_timing_configure(log)) return false;
    session_profile = sceIoRemove("ux0:/data/SW_RACER/session-profile.txt") >= 0;
    if (session_profile) {
        session_started = sceKernelGetProcessTimeWide();
        race_tick_enable_memory_profile();
        fputs("session_profile=active\n", log);
    }
    if (sceIoRemove("ux0:/data/SW_RACER/callback-limit.txt") >= 0) guest_callback_limit = 5000000;
#endif
    fprintf(log, "guest_callback_limit=%u\n", (unsigned)guest_callback_limit);
#if VITA_GOG_RACE_PLAY
    text_entry_log(log);
    movie_player_configure(log);
    course_textures_open(log);
    picture_limit_off = sceIoRemove("ux0:/data/SW_RACER/picture-limit-off.txt") >= 0;
    fprintf(log, "picture_limit=%s\n", picture_limit_off ? "off" : "60");
#endif
    uint8_t *image = load_gog_pe(exe, log);
    if (image == NULL) {
        return false;
    }
    UnimplementedImports unimplemented = {0};
    if (!bind_win32_imports(image, log, &unimplemented)) {
        fputs("error=bind_win32_imports\n", log);
        free(image);
        return false;
    }

    fprintf(log, "engine=Unicorn 2.1.4 x86\nunimplemented_imports=%u\nstage=uc_open\n", unimplemented.count);
    fflush(log);
    uc_engine *uc = NULL;
    bool passed = false;
    configure_guest_pc_profile();
    if (check(log, "open", uc_open(UC_ARCH_X86, UC_MODE_32, &uc))) {
        Probe probe = {.log = log, .unimplemented = &unimplemented};
#if VITA_GOG_RACE_PLAY
        probe.window.quit_menu_probe = gog_isolated_saves
            && sceIoRemove("ux0:/data/SW_RACER/quit-menu-probe.txt") >= 0;
#endif
        probe.draw.log = log;
        probe.draw.graphics = &probe.graphics;
#if VITA_GOG_RACE_PLAY
        static_track_install(&probe.draw);
        world_renderer_install(uc, &probe.draw);
        wide_view_install(log);
#endif
        bool isolated_saves = false;
#if VITA_GOG_RACE_PLAY
        isolated_saves = gog_isolated_saves;
#endif
        bool files_ready = win32_files_open(&probe.files, executable_path, isolated_saves, log);
        win32_version_init(&probe.version, image, IMAGE_SIZE);
        if (files_ready && probe.files.media_present) {
            win32_registry_mount_game_media(&probe.registry);
        }
        fprintf(log, "version_resource_bytes=%" PRIu32 " game_media_path=%s\n",
            probe.version.size, probe.files.media_present ? "D:\\" : "-");
        const bool guest_ready = files_ready
            && check(log, "cache_size", uc_ctl_set_tcg_buffer_size(uc, (uint32_t)TCG_CACHE_BYTES))
            && setup_guest(uc, image, log);
#if VITA_GOG_CLIP_RECOMP
        if (guest_ready) {
            passed = run_clip_recomp_test(uc, log);
        }
#endif
        bool execution_ready = guest_ready && !VITA_GOG_CLIP_RECOMP && setup_import_hooks(uc, &probe);
#if VITA_GOG_RACE_PLAY && !VITA_GOG_HUD_CAPTURE && !VITA_GOG_TRACK_CACHE && !VITA_GOG_LIVE_INDEX_CACHE
        if (execution_ready && !render_thread_configure(log)) {
            execution_ready = false;
            fputs("render_thread_error=configure\n", log);
        }
#endif
#if VITA_GOG_CLIP_LIVE
        if (execution_ready && !clip_live_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=clip_live_hooks\n", log);
        }
#endif
#if VITA_GOG_RACE_DRIVE
        if (execution_ready && !race_drive_install(uc, &probe.input, log)) {
            execution_ready = false;
            fputs("error=race_drive_hook\n", log);
        }
#if VITA_GOG_RACE_PLAY
        if (execution_ready && gog_isolated_saves) {
            const bool scene_cost_a = sceIoRemove("ux0:/data/SW_RACER/scene-cost-live-a.txt") >= 0;
            const bool scene_cost_b = sceIoRemove("ux0:/data/SW_RACER/scene-cost-live-b.txt") >= 0;
            if (scene_cost_a || scene_cost_b) {
                execution_ready = scene_cost_a != scene_cost_b && race_drive_boonta_world() == BOONTA_WORLD_OFF;
                race_tick_scene_cost_probe(execution_ready, scene_cost_b);
                fprintf(log, "scene_cost_live arm=%s valid=%u\n", scene_cost_b ? "skip" : "normal", execution_ready);
            }
        }
        if (execution_ready && (race_drive_boonta_world() != BOONTA_WORLD_OFF || race_drive_boonta_tick_profile())
            && !install_boonta_occlusion_timing(uc, &probe)) {
            execution_ready = false;
            fputs("boonta_world_error=occlusion_timing_hooks\n", log);
        }
        probe.occlusion_audit = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-occlusion-audit.txt") >= 0;
        probe.audio_tail_trace = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-audio-tail-trace.txt") >= 0;
        probe.audio_draw_prefix = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-audio-draw-prefix.txt") >= 0;
        if (probe.audio_tail_trace) vita_audio_trace_enable();
        if (execution_ready && (probe.occlusion_audit || probe.audio_tail_trace || probe.audio_draw_prefix
                || render_thread_producer_trace_enabled() || render_thread_list_worker_available())
            && !install_producer_guest_tail(uc, &probe)) {
            execution_ready = false;
            fputs("render_producer_trace_error=guest_tail\n", log);
        }
        if (execution_ready && !menu_quad_install(uc, log)) execution_ready = false;
        if (execution_ready && (race_drive_benchmark_time_laps() || race_drive_model_timing())) {
            vita_audio_measure();
        }
        if (execution_ready && race_drive_benchmark_time_laps()) {
            probe.lap_account = calloc(1, sizeof(*probe.lap_account));
            if (!probe.lap_account) fputs("lap_account=allocation_failed\n", log);
        }
        if (execution_ready && (race_drive_menu_tick_trial() || (probe.lap_account && race_drive_mesh_diagnostics()))
            && (!probe.lap_account || !install_menu_timing(uc, &probe))) {
            execution_ready = false;
            fputs("error=menu_timing_hooks\n", log);
        }
        probe.original_vehicle_session = race_drive_vehicle_original();
        probe.files.indexed_wave_opens = race_drive_indexed_wave_opens();
        probe.files.benchmark_cached_paths = race_drive_benchmark_port_paths();
        probe.files.measure_wave_io = session_profile || race_drive_benchmark_wave_io() || race_drive_benchmark_list_memory();
        if (execution_ready && race_drive_audio_enabled() && vita_audio_open(log) && probe.files.indexed_wave_opens) {
            if (gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-sfx-preload.txt") >= 0)
                fprintf(log, "race_sfx_preload=%s\n", win32_files_enable_race_sfx(&probe.files) ? "loader" : "unavailable");
            probe.files.async_effects = sceIoRemove("ux0:/data/SW_RACER/race-sfx-sync.txt") < 0;
            probe.files.async_outside_race = sceIoRemove("ux0:/data/SW_RACER/flight-voice-old.txt") < 0;
            fprintf(log, "race_sfx_async=%u outside_race=%u\n", probe.files.async_effects, probe.files.async_outside_race);
            win32_audio_start_voice_worker(log, &probe.files);
        }
#endif
#endif
#if VITA_GOG_FACE_PACK
        if (execution_ready && !face_pack_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=face_pack_hooks\n", log);
        }
#endif
#if VITA_GOG_LIGHT_REPLAY
        if (execution_ready && !light_replay_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=light_replay_hooks\n", log);
        }
#endif
#if VITA_GOG_MODEL_COLOR
        if (execution_ready && !model_color_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=model_color_hooks\n", log);
        }
#endif
#if VITA_GOG_CAMERA_PROJECTION
        if (execution_ready && !camera_projection_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=camera_projection_hooks\n", log);
        }
#endif
#if VITA_GOG_FACE_GEOMETRY
        if (execution_ready && !face_geometry_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=face_geometry_hooks\n", log);
        }
#endif
#if VITA_GOG_MESH_TRANSFORM
        if (execution_ready && !mesh_transform_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=mesh_transform_hooks\n", log);
        }
#endif
#if VITA_GOG_COLLISION_LIVE
        if (execution_ready && !probe.original_vehicle_session && !collision_live_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=collision_live_hooks\n", log);
        }
#endif
#if VITA_GOG_SPLINE_MATRIX
        if (execution_ready && !probe.original_vehicle_session && !spline_matrix_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=spline_matrix_hooks\n", log);
        }
#endif
#if VITA_GOG_RACE_TICK
        if (execution_ready && !race_tick_install(uc, log)) {
            execution_ready = false;
            fputs("error=race_tick_hook\n", log);
        }
#endif
#if VITA_GOG_WORLD_CULL
        if (execution_ready && !world_cull_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=world_cull_hooks\n", log);
        }
#endif
#if VITA_GOG_MESH_FACE_BATCH
        if (execution_ready && !mesh_face_batch_install(uc, log, (ClipImage){image, IMAGE_BASE, IMAGE_SIZE})) {
            execution_ready = false;
            fputs("error=mesh_face_batch_hooks\n", log);
        }
#endif
        if (execution_ready) {
#if VITA_GOG_FRAME_GAP
            frame_gap_open(uc, log);  // every hook is in place
#endif
            fprintf(log, "stage=execute entry=0x%08x image_size=0x%x\n", ENTRY, IMAGE_SIZE);
            fflush(log);
#if VITA_GOG_RACE_PLAY
            unicorn_ledger_open(uc, log, &probe.graphics_host_us, &probe.win32_host_us);
            unicorn_ledger_begin(LEDGER_MAIN, 0, ENTRY);
#endif
            uc_err status = uc_emu_start(uc, ENTRY, WIN_MAIN, 0, 100000);
#if VITA_GOG_RACE_PLAY
            unicorn_ledger_end();
#endif
            uint32_t ip = 0;
            bool executed = check(log, "execute", status);
            bool read_ip = check(log, "read_eip", uc_reg_read(uc, UC_X86_REG_EIP, &ip));
            fprintf(log, "stop=0x%08" PRIx32 " imports=%u\n", ip, probe.reached);
            passed = executed && read_ip && !probe.mismatch && ip == WIN_MAIN
                && verify_win_main(uc, &probe);
            if (passed) {
#if VITA_GOG_RACE_PLAY
                scene_tick_probe_configure(log);
                write_set_configure(log);
                const bool view_ready = race_view_serial_open(uc, log, execute_race_view, &probe);
#else
                const bool view_ready = true;
#endif
                probe.inside_win_main = true;
                fputs("stage=execute_win_main\n", log);
                fflush(log);
                executed = view_ready && execute_guest_range(uc, &probe, WIN_MAIN, 0, 0);
#if VITA_GOG_RACE_PLAY
                if (executed && race_drive_boonta_world() == BOONTA_WORLD_REPLAY) {
                    executed = run_boonta_replay(uc, &probe);
                }
                if (race_tick_scene_tail_running()) executed = join_parallel_scene(&probe) && executed;
                boonta_replay_close();
                scene_tick_probe_close();
                race_view_serial_close();
#endif
                read_ip = check(log, "read_win_main_eip", uc_reg_read(uc, UC_X86_REG_EIP, &ip));
                fprintf(log, "win_main_stop=0x%08" PRIx32 " imports=%u\n", ip, probe.reached);
                fprintf(log, "timer_calls=%u\n", probe.timer_calls);
                fprintf(log, "directdraw_objects=%u display_mode_callbacks=%u d3d_device_callbacks=%u\n",
                    probe.draw.created_count, probe.draw.mode_callbacks, probe.draw.d3d_callbacks);
                fprintf(log, "display_mode_changes=%u directdraw_surfaces=%u directdraw_presented_frames=%u"
                    " d3d_depth_callbacks=%u\n",
                    probe.draw.mode_changes, probe.draw.created_surfaces, probe.draw.presented_frames,
                    probe.draw.depth_callbacks);
                fprintf(log, "d3d_devices=%u d3d_active_viewports=%u\n",
                    probe.draw.created_d3d_devices, probe.draw.active_viewports);
                fprintf(log, "d3d_render_state_changes=%u d3d_texture_stage_changes=%u surface_copies=%u\n",
                    probe.draw.render_state_changes, probe.draw.texture_stage_changes, probe.draw.surface_copies);
                fprintf(log, "directinput_acquired=%u input_state_reads=%u input_event_reads=%u input_events=%u\n",
                    (unsigned)probe.input.acquired, probe.input.state_reads, probe.input.event_reads,
                    probe.input.delivered_events);
                fprintf(log, "joystick_acquired=%u joystick_reads=%u joystick_x_min=%" PRId32
                    " joystick_x_max=%" PRId32 "\n", (unsigned)probe.input.joystick_acquired,
                    probe.input.joystick_reads, probe.input.joystick_x_min, probe.input.joystick_x_max);
                fprintf(log, "texture_loads=%u heap_alloc_calls=%u file_read_calls=%u asset_cache_hits=%u\n",
                    probe.draw.loaded_textures, probe.import_calls[HEAP_ALLOC], probe.import_calls[READ_FILE],
                    probe.files.cache_hits);
                fprintf(log, "d3d_draw_batches=%u d3d_triangles=%u d3d_gpu_frames=%u\n",
                    probe.draw.drawn_batches, probe.draw.drawn_triangles, probe.draw.gpu_frames);
                fprintf(log, "directdraw_primary_frames=%u draw_method_errors=%u\n",
                    probe.draw.primary_frames, probe.draw_method_errors);
                const bool import_exit = probe.stopped_import != 0 && ip == probe.stopped_import;
                passed = executed && read_ip && !probe.mismatch && (probe.guest_menu_exited || import_exit
#if VITA_GOG_RACE_PLAY
                    || race_drive_headless_done()
#endif
                );
            }
        }
        stop_guest_pc_profile(log);
#if VITA_GOG_RACE_PLAY
        movie_start_close();  // before the render thread, the sound and the report it uses
        unicorn_ledger_close();
        race_report_end();
        win32_draw_deferred_flip_report(&probe.draw);
        report_lap_account(&probe);
        passed = render_thread_finish_frames(log) && passed;
        vita_graphics_report_runtime(log);
        gpu_timing_report(log);
#if VITA_GOG_RACE_SCENE
        world_cull_preview_report(log);
#endif
        if (session_profile) {
            sample_session(&probe, sceKernelGetProcessTimeWide());
            report_session(log);
        }
        if (!probe.draw.gpu_frames) win32_files_save_wave_cache(&probe.files, log);
        win32_audio_stop_voice_worker();
        if (probe.audio_draw_prefix) fprintf(log, "race_audio_draw_prefix frames=%u\n", probe.audio_draw_published);
        win32_files_report_race_sfx(&probe.files, log);
        win32_audio_report(log, 0);
        vita_audio_close(log);
#endif
#if VITA_GOG_MESH_FACE_WORKER || VITA_GOG_MESH_GROUP_WORKER
        mesh_face_batch_shutdown();
#endif
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
        face_list_stream_shutdown();
#endif
        passed = check(log, "close", uc_close(uc)) && passed;
#if VITA_GOG_RACE_TICK
#if VITA_GOG_FRAME_GAP
        frame_gap_report();
#endif
        race_tick_close();
#endif
#if VITA_GOG_RACE_PLAY
        world_renderer_close();
        static_track_close();
#endif
        win32_draw_close(&probe.draw);
#if VITA_GOG_RACE_PLAY
        vita_graphics_stream_close();
        render_thread_close();
#endif
#if VITA_GOG_LIVE_INDEX_CACHE
        vita_graphics_index_close();
#endif
#if VITA_GOG_TRACK_CACHE
        vita_graphics_track_close();
#endif
        destroy_win32_heap(&probe.win32_heap);
        if (files_ready) {
            win32_files_close(&probe.files);
        }
    }
    free(image);
#if VITA_GOG_RACE_PLAY && VITA_GOG_COLLISION_LIVE
    if (race_drive_headless_done()) collision_tick_bounds_summary(log);
#endif
#if VITA_GOG_ARM_PROFILE_TRAIN
    if (passed && race_drive_headless_done()) {
        extern void arm_profile_dump(FILE *report);
        arm_profile_dump(log);
    }
#endif
    if (passed && !VITA_GOG_CLIP_RECOMP) {
#if VITA_GOG_RACE_PLAY
        fputs(race_drive_headless_done() ? "milestone=Boonta_benchmark\n" : "milestone=WinMain_import_boundary\n", log);
#else
        fputs("milestone=WinMain_import_boundary\n", log);
#endif
    }
    return passed;
}
