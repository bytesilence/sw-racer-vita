#ifndef VITA_WIN32_FILES_H
#define VITA_WIN32_FILES_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

enum {
    WIN32_FILE_HANDLE_COUNT = 32,
    WIN32_FILE_SEARCH_COUNT = 8,
    WIN32_ASSET_CACHE_COUNT = 6,
    WIN32_NATIVE_PATH_SIZE = 512,
    WIN32_ERROR_FILE_NOT_FOUND = 2,
    WIN32_ERROR_ACCESS_DENIED = 5,
    WIN32_ERROR_INVALID_HANDLE = 6,
    WIN32_ERROR_INVALID_PARAMETER = 87,
};

typedef enum {
    WIN32_FILES_CREATE = 1,
    WIN32_FILES_CREATE_DIRECTORY,
    WIN32_FILES_DELETE,
    WIN32_FILES_READ,
    WIN32_FILES_WRITE,
    WIN32_FILES_SEEK,
    WIN32_FILES_CLOSE,
    WIN32_FILES_DRIVE_TYPE,
    WIN32_FILES_VOLUME_INFORMATION,
    WIN32_FILES_FIND_FIRST,
    WIN32_FILES_FIND_NEXT,
    WIN32_FILES_FIND_CLOSE,
    WIN32_FILES_TIME_LOCAL,
    WIN32_FILES_TIME_SYSTEM,
    WIN32_FILES_TIME_ZONE,
} Win32FileCall;

typedef struct {
    char path[WIN32_NATIVE_PATH_SIZE];
    uint8_t *bytes;
    uint32_t size;
    int block;  // own memory block that holds bytes, 0: newlib heap
} Win32CachedAsset;

typedef struct {
    int native;
    const Win32CachedAsset *asset;
    int64_t position;
    char *wav_path;
} Win32File;

typedef struct {
    int saved, original;
    char pattern[260];
    char overlay[WIN32_NATIVE_PATH_SIZE];
} Win32FileSearch;

typedef struct Win32WaveCache Win32WaveCache;
typedef struct Win32RaceSfx Win32RaceSfx;
struct Win32PictureFiles;

typedef struct {
    uint64_t open_us, miss_us, read_us, seek_us;
    unsigned opened, missed, bulk_loads;
} Win32WaveIo;

typedef struct {
    char root[128];
    char save_root[WIN32_NATIVE_PATH_SIZE];
    Win32File handles[WIN32_FILE_HANDLE_COUNT];
    Win32FileSearch searches[WIN32_FILE_SEARCH_COUNT];
    Win32CachedAsset assets[WIN32_ASSET_CACHE_COUNT];
    struct Win32PictureFiles *pictures;  // 11.45
    unsigned cache_hits;
    bool benchmark_cached_paths;
    unsigned cached_path_calls[2], cached_path_mismatches;
    uint64_t cached_path_us[2];
    Win32WaveCache *wave_cache;
    Win32RaceSfx *race_sfx;
    Win32WaveIo wave_io;
    bool media_present, wav_case_insensitive, tried_wave_cache;
    bool indexed_wave_opens, measure_wave_io;
    bool wave_headers_read, block_cache_off;
    bool async_effects;  // 11.03: race effects, not only voices, load on the voice worker (marker race-sfx-sync: off)
    bool async_outside_race;  // 11.90: before the start and behind the times as well (marker flight-voice-old: off)
} Win32Files;

typedef struct {
    uint32_t rate, bits, stereo, offset, bytes;
} Win32WaveInfo;

typedef enum { WIN32_WAVE_FALLBACK, WIN32_WAVE_MISSING, WIN32_WAVE_READY } Win32WaveProbe;

Win32WaveProbe win32_file_probe_wave(uc_engine *uc, Win32Files *files, uint32_t path, Win32WaveInfo *info, Win32WaveInfo **pending);
Win32WaveProbe win32_file_search_wave(Win32Files *files, const char *folders, const char *name, Win32WaveInfo *info, unsigned *missing);
void win32_file_remember_wave(Win32Files *files, Win32WaveInfo *pending, const Win32WaveInfo *info);
void win32_files_save_wave_cache(Win32Files *files, FILE *log);
void win32_files_report_pictures(const Win32Files *files, FILE *log);
const uint8_t *win32_files_default_material(uint32_t *size);  // 11.45: NULL before the game opened it
void win32_files_report_wave_io(Win32Files *files, FILE *log);
void win32_files_report_cached_paths(const Win32Files *files, FILE *log, const char *stage);
bool win32_file_read_wave(Win32Files *files, uint32_t handle, uint32_t offset, void *bytes, uint32_t size);
bool win32_file_voice_path(uc_engine *uc, Win32Files *files, uint32_t guest_path,
    uint32_t offset, uint32_t size, char native[WIN32_NATIVE_PATH_SIZE]);

bool win32_files_enable_race_sfx(Win32Files *files);
bool win32_files_prefill_race_sfx(Win32Files *files);
void win32_files_report_race_sfx(const Win32Files *files, FILE *log);

unsigned win32_files_copy_tree(const char *source, const char *target, unsigned *failed);
bool win32_files_open(Win32Files *files, const char *executable_path, bool isolated_saves, FILE *log);
void win32_files_close(Win32Files *files);
bool win32_is_file_handle(const Win32Files *files, uint32_t handle);
const char *win32_file_wav_path(const Win32Files *files, uint32_t handle);
uint32_t win32_file_call(uc_engine *uc, Win32Files *files, FILE *log, Win32FileCall call,
    const uint32_t *args, uint32_t *error);

#endif
