#include "win32_files.h"
#if VITA_GOG_WORLD_CULL
#include "world_renderer.h"
#endif

#include <ctype.h>
#include <inttypes.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/rtc.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum {
    FILE_HANDLE_BASE = 0x72000000,
    SEARCH_HANDLE_BASE = 0x72000100,
    NATIVE_PATH_SIZE = WIN32_NATIVE_PATH_SIZE,
    MAX_CACHE_ASSET_BYTES = 4 * 1024 * 1024,
    CREATE_NEW = 1, CREATE_ALWAYS = 2, OPEN_EXISTING = 3, OPEN_ALWAYS = 4, TRUNCATE_EXISTING = 5,
    WIN32_ERROR_IO_DEVICE = 1117,
    WIN32_ERROR_TOO_MANY_OPEN_FILES = 4,
    WIN32_ERROR_ALREADY_EXISTS = 183,
    WIN32_ERROR_PATH_NOT_FOUND = 3,
    WIN32_ERROR_NO_MORE_FILES = 18,
    GENERIC_WRITE = 0x40000000,
    DRIVE_NO_ROOT_DIR = 1,
    DRIVE_FIXED = 3,
    DRIVE_CDROM = 5,
};

enum { RACE_SFX_FILES = 32, RACE_SFX_FILE_LIMIT = 128 * 1024, RACE_SFX_BUDGET = 2 * 1024 * 1024 };
struct Win32RaceSfx {
    Win32CachedAsset waves[RACE_SFX_FILES];
    atomic_uint published;
    int directory;
    unsigned next_folder, loaded_bytes, errors, hits, copied_bytes;
    uint64_t loader_us, longest_us;
};

// 11.45: the TGA pictures of the menus stay in memory. The game reads the same 75 to 83 files twice at the start and again after every
// race: the path, the open and the first block of a small file took longer than its pixels, and two of the files do not exist (each of
// them a search through three folders). Marker picture-files-card: from the card each time as until 11.44. Only the files the game asks
// for; it cannot write below data/images (save_path).
enum { PICTURE_FILES = 112, PICTURE_NAME = 48, PICTURE_SMALL = 64 * 1024, PICTURE_POOL = 768 * 1024, PICTURE_LARGE_MOST = 1024 * 1024,
    PICTURE_MEMORY_LEFT = 12 * 1024 * 1024 };
typedef struct {
    char name[PICTURE_NAME];
    Win32CachedAsset asset;  // bytes NULL: the file does not exist
} PictureFile;
typedef struct Win32PictureFiles {
    PictureFile *files[PICTURE_FILES];
    uint8_t *pool;
    int pool_block;
    uint32_t pool_used, large_bytes;
    unsigned count, hits, missing, refused, reported;
    bool off;
} Win32PictureFiles;

static const uint32_t generic_read = UINT32_C(0x80000000);
static void close_pictures(Win32Files *files);
// 11.45: data/default.mat for the short way of the material loader (load_paths.c); known after the game opened it once.
static const Win32CachedAsset *default_material;

static uint32_t resolve_path(const Win32Files *files, const char *guest, char native[NATIVE_PATH_SIZE]);

static bool copy_save_file(const char *source, const char *target)
{
    const SceUID input = sceIoOpen(source, SCE_O_RDONLY, 0);
    if (input < 0) return false;
    const SceUID output = sceIoOpen(target, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_EXCL, 0666);
    bool ok = output >= 0;
    uint8_t block[4096];
    while (ok) {
        const int size = sceIoRead(input, block, sizeof(block));
        if (size <= 0) {
            ok = size == 0;
            break;
        }
        int written = 0;
        while (written < size) {
            const int count = sceIoWrite(output, block + written, size - written);
            if (count <= 0) {
                ok = false;
                break;
            }
            written += count;
        }
    }
    if (output >= 0 && sceIoClose(output) < 0) ok = false;
    if (sceIoClose(input) < 0) ok = false;
    return ok;
}

static bool copy_save_tree(const char *source, const char *target, unsigned depth, unsigned *copied)
{
    enum { MISSING_PATH = 0x80010002u, MAX_SAVE_DEPTH = 8 };
    if (depth >= MAX_SAVE_DEPTH) return false;
    const SceUID dir = sceIoDopen(source);
    if ((uint32_t)dir == MISSING_PATH && depth == 0) return true;
    if (dir < 0) return false;
    bool ok = true;
    SceIoDirent entry;
    int next = 0;
    while (ok) {
        memset(&entry, 0, sizeof(entry));
        next = sceIoDread(dir, &entry);
        if (next <= 0) break;
        if (!strcmp(entry.d_name, ".") || !strcmp(entry.d_name, "..")) continue;
        char from[NATIVE_PATH_SIZE], to[NATIVE_PATH_SIZE];
        const int from_size = snprintf(from, sizeof(from), "%s/%s", source, entry.d_name);
        const int to_size = snprintf(to, sizeof(to), "%s/%s", target, entry.d_name);
        if (from_size <= 0 || (size_t)from_size >= sizeof(from) || to_size <= 0 || (size_t)to_size >= sizeof(to)
            || strchr(entry.d_name, '/') || strchr(entry.d_name, '\\')) {
            ok = false;
        } else if (SCE_S_ISDIR(entry.d_stat.st_mode)) {
            ok = sceIoMkdir(to, 0777) >= 0 && copy_save_tree(from, to, depth + 1, copied);
        } else if (SCE_S_ISREG(entry.d_stat.st_mode)) {
            ok = copy_save_file(from, to);
            *copied += ok;
        } else {
            ok = false;
        }
    }
    return sceIoDclose(dir) >= 0 && next >= 0 && ok;
}

// Marker copy-data-to-ux0 (test Vita): the game files of uma0: go to ux0:data/SW_RACER, where a Vita without uma0: has them.
// Files that are there with the same size stay, the hidden files macOS leaves on the card stay out.
unsigned win32_files_copy_tree(const char *source, const char *target, unsigned *failed)
{
    enum { BLOCK = 512 * 1024, DEPTH = 8 };
    static uint8_t *block;
    static unsigned depth;
    if (!block && !(block = malloc(BLOCK))) return 0;
    const SceUID directory = depth < DEPTH ? sceIoDopen(source) : -1;
    if (directory < 0) {
        ++*failed;
        return 0;
    }
    ++depth;
    sceIoMkdir(target, 0777);
    unsigned copied = 0;
    SceIoDirent entry;
    for (memset(&entry, 0, sizeof(entry)); sceIoDread(directory, &entry) > 0; memset(&entry, 0, sizeof(entry))) {
        if (entry.d_name[0] == '.') continue;
        char from[NATIVE_PATH_SIZE], to[NATIVE_PATH_SIZE];
        if (snprintf(from, sizeof(from), "%s/%s", source, entry.d_name) >= (int)sizeof(from)
            || snprintf(to, sizeof(to), "%s/%s", target, entry.d_name) >= (int)sizeof(to)) {
            ++*failed;
            continue;
        }
        if (SCE_S_ISDIR(entry.d_stat.st_mode)) {
            copied += win32_files_copy_tree(from, to, failed);
            continue;
        }
        SceIoStat there;
        if (sceIoGetstat(to, &there) >= 0 && there.st_size == entry.d_stat.st_size) continue;
        const SceUID input = sceIoOpen(from, SCE_O_RDONLY, 0), output = sceIoOpen(to, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        int count = -1;
        while (input >= 0 && output >= 0 && (count = sceIoRead(input, block, BLOCK)) > 0)
            if (sceIoWrite(output, block, count) != count) {
                count = -1;
                break;
            }
        if (input >= 0) sceIoClose(input);
        if (output >= 0) sceIoClose(output);
        if (count) ++*failed;
        else ++copied;
    }
    sceIoDclose(directory);
    --depth;
    return copied;
}

bool win32_files_open(Win32Files *files, const char *executable_path, bool isolated_saves, FILE *log)
{
    // 10.27: both shortcuts are on in every session; the markers bring back the card accesses until 10.26 for one start.
    files->wave_headers_read = sceIoRemove("ux0:/data/SW_RACER/wave-headers-read.txt") >= 0;
    files->block_cache_off = sceIoRemove("ux0:/data/SW_RACER/block-cache-off.txt") >= 0;
    files->pictures = calloc(1, sizeof(*files->pictures));
    if (files->pictures) files->pictures->off = sceIoRemove("ux0:/data/SW_RACER/picture-files-card.txt") >= 0;
    fprintf(log, "file_shortcuts wave_headers=%s block_cache=%s pictures=%s\n", files->wave_headers_read ? "read" : "derived",
        files->block_cache_off ? "off" : "on", files->pictures && !files->pictures->off ? "memory" : "card");
    const char *separator = strrchr(executable_path, '/');
    if (separator == NULL || (size_t)(separator - executable_path) >= sizeof(files->root)) {
        return false;
    }
    size_t length = (size_t)(separator - executable_path);
    memcpy(files->root, executable_path, length);
    files->root[length] = '\0';
    for (unsigned i = 0; i < WIN32_FILE_HANDLE_COUNT; ++i) {
        files->handles[i].native = -1;
    }
    for (unsigned i = 0; i < WIN32_FILE_SEARCH_COUNT; ++i) {
        files->searches[i].saved = -1;
        files->searches[i].original = -1;
    }
    const int save_len = snprintf(files->save_root, sizeof(files->save_root), "%s/save", files->root);
    if (save_len <= 0 || (size_t)save_len >= sizeof(files->save_root)) return false;
    if (isolated_saves) {
        char persistent[NATIVE_PATH_SIZE];
        memcpy(persistent, files->save_root, save_len + 1);
        const int isolated_len = snprintf(files->save_root, sizeof(files->save_root), "%s/save-benchmark-%" PRIu64,
            files->root, sceKernelGetSystemTimeWide());
        unsigned copied = 0;
        const bool ready = isolated_len > 0 && (size_t)isolated_len < sizeof(files->save_root)
            && sceIoMkdir(files->save_root, 0777) >= 0
            && copy_save_tree(persistent, files->save_root, 0, &copied);
        fprintf(log, "benchmark_save=%s files=%u path=%s\n", ready ? "isolated" : "error", copied, files->save_root);
        if (!ready) return false;
        // Marker all-courses: every course in Free Play, only in this copy (masks of the four circuits, guest 0xe364ac).
        if (sceIoRemove("ux0:/data/SW_RACER/all-courses.txt") >= 0) {
            static const uint8_t courses[] = {0x7f, 0x7f, 0x7f, 0x0f};
            enum { COURSE_MASKS = 0x10 };
            char saved[NATIVE_PATH_SIZE];
            const int saved_len = snprintf(saved, sizeof(saved), "%s/data/player/tgfd.dat", files->save_root);
            const SceUID fd = saved_len > 0 && (size_t)saved_len < sizeof(saved) ? sceIoOpen(saved, SCE_O_WRONLY, 0) : -1;
            const bool written = fd >= 0 && sceIoPwrite(fd, courses, sizeof(courses), COURSE_MASKS) == (int)sizeof(courses);
            if (fd >= 0) sceIoClose(fd);
            fprintf(log, "benchmark_courses=%s\n", written ? "all" : "error");
        }
        // Marker all-racers: every racer in Free Play, only in this copy. The same two words as the game's own cheat (0x43d9e1: guest
        // 0xe364b0 for all profiles, 0xe364e8 for the first one).
        if (sceIoRemove("ux0:/data/SW_RACER/all-racers.txt") >= 0) {
            static const uint32_t racers = 0x0fffffff;
            static const unsigned places[] = {0x14, 0x4c};
            char saved[NATIVE_PATH_SIZE];
            const int saved_len = snprintf(saved, sizeof(saved), "%s/data/player/tgfd.dat", files->save_root);
            const SceUID fd = saved_len > 0 && (size_t)saved_len < sizeof(saved) ? sceIoOpen(saved, SCE_O_WRONLY, 0) : -1;
            bool written = fd >= 0;
            for (unsigned i = 0; i < sizeof(places) / sizeof(*places); ++i)
                written = written && sceIoPwrite(fd, &racers, sizeof(racers), places[i]) == (int)sizeof(racers);
            if (fd >= 0) sceIoClose(fd);
            fprintf(log, "benchmark_racers=%s\n", written ? "all" : "error");
        }
    }
    char marker[NATIVE_PATH_SIZE];
    SceIoStat status;
    files->media_present = resolve_path(files, "data/anims/PlanetG.znm", marker) == 0
        && sceIoGetstat(marker, &status) >= 0 && SCE_S_ISREG(status.st_mode) && status.st_size > 0;
    // The sound bank probes several directories for each filename. On FAT, a
    // failed direct lookup already includes the case-insensitive search.
    const int probe = snprintf(marker, sizeof(marker), "%s/DATA/WAVS/22k/SFX_SELECT_PULSE1.WAV", files->root);
    files->wav_case_insensitive = probe > 0 && (size_t)probe < sizeof(marker)
        && sceIoGetstat(marker, &status) >= 0 && SCE_S_ISREG(status.st_mode);
    return true;
}

static void close_search(Win32FileSearch *search)
{
    if (search->saved >= 0) {
        sceIoDclose(search->saved);
    }
    if (search->original >= 0) {
        sceIoDclose(search->original);
    }
    *search = (Win32FileSearch){.saved = -1, .original = -1};
}

static void release_asset(uint8_t *bytes, int block)
{
    if (block > 0) sceKernelFreeMemBlock(block);
    else free(bytes);
}

void win32_files_close(Win32Files *files)
{
    Win32RaceSfx *sfx = files->race_sfx;
    if (sfx) {
        if (sfx->directory >= 0) sceIoDclose(sfx->directory);
        const unsigned count = atomic_load_explicit(&sfx->published, memory_order_acquire);
        for (unsigned index = 0; index < count; ++index) free(sfx->waves[index].bytes);
        free(sfx);
    }
    free(files->wave_cache);
    for (unsigned i = 0; i < WIN32_FILE_HANDLE_COUNT; ++i) {
        if (files->handles[i].native >= 0) {
            sceIoClose(files->handles[i].native);
        }
        free(files->handles[i].wav_path);
        files->handles[i] = (Win32File){.native = -1};
    }
    for (unsigned i = 0; i < WIN32_FILE_SEARCH_COUNT; ++i) {
        close_search(&files->searches[i]);
    }
    default_material = NULL;
    close_pictures(files);
    for (unsigned i = 0; i < WIN32_ASSET_CACHE_COUNT; ++i) {
        release_asset(files->assets[i].bytes, files->assets[i].block);
    }
}

bool win32_is_file_handle(const Win32Files *files, uint32_t handle)
{
    if (handle < FILE_HANDLE_BASE || handle >= FILE_HANDLE_BASE + WIN32_FILE_HANDLE_COUNT) {
        return false;
    }
    const Win32File *file = &files->handles[handle - FILE_HANDLE_BASE];
    return file->native >= 0 || file->asset != NULL;
}

const char *win32_file_wav_path(const Win32Files *files, uint32_t handle)
{
    return win32_is_file_handle(files, handle) ? files->handles[handle - FILE_HANDLE_BASE].wav_path : NULL;
}

static bool read_guest_path(uc_engine *uc, uint32_t address, char *path, size_t capacity)
{
    if (address == 0) {
        return false;
    }
    for (size_t i = 0; i < capacity;) {
        uint64_t start = (uint64_t)address + i;
        size_t bytes = 4096 - (start & 4095);
        if (bytes > capacity - i) {
            bytes = capacity - i;
        }
        if (uc_mem_read(uc, start, path + i, bytes) != UC_ERR_OK) {
            return false;
        }
        for (size_t end = i + bytes; i < end; ++i) {
            if (path[i] == '\0') {
                return i != 0;
            }
            if (path[i] == '\\') {
                path[i] = '/';
            }
        }
    }
    return false;
}

static unsigned char fold_ascii(unsigned char ch)
{
    return ch >= 'A' && ch <= 'Z' ? ch + 'a' - 'A' : ch;
}

static bool match_name(const char *left, const char *right, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if (fold_ascii((unsigned char)left[i]) != fold_ascii((unsigned char)right[i])) {
            return false;
        }
    }
    return true;
}

bool win32_files_enable_race_sfx(Win32Files *files)
{
    files->race_sfx = calloc(1, sizeof(*files->race_sfx));
    if (!files->race_sfx) return false;
    files->race_sfx->directory = -1;
    atomic_init(&files->race_sfx->published, 0);
    return true;
}

static bool load_race_sfx(Win32CachedAsset *asset, const char *root, const char *folder,
    const char *name, uint32_t bytes)
{
    const int length = snprintf(asset->path, sizeof(asset->path), "%s/%s/%s", root, folder, name);
    if (length <= 0 || (size_t)length >= sizeof(asset->path)) return false;
    uint8_t *data = malloc(bytes);
    if (!data) return false;
    const SceUID file = sceIoOpen(asset->path, SCE_O_RDONLY, 0);
    uint32_t done = 0;
    while (file >= 0 && done < bytes) {
        const int got = sceIoRead(file, data + done, bytes - done);
        if (got <= 0 || (uint32_t)got > bytes - done) break;
        done += got;
    }
    if (file >= 0) sceIoClose(file);
    if (done != bytes) {
        free(data);
        return false;
    }
    asset->bytes = data;
    asset->size = bytes;
    return true;
}

bool win32_files_prefill_race_sfx(Win32Files *files)
{
    static const char *const folders[] = {"data/wavs/22K", "data/wavs/11K"};
    static const char effect_prefix[] = "sfx_crash_";
    Win32RaceSfx *sfx = files->race_sfx;
    if (!sfx) return false;
    const unsigned slot = atomic_load_explicit(&sfx->published, memory_order_relaxed);
    if (slot == RACE_SFX_FILES || sfx->loaded_bytes == RACE_SFX_BUDGET) return false;
    for (;;) {
        if (sfx->directory < 0) {
            if (sfx->next_folder == sizeof(folders) / sizeof(*folders)) return false;
            const char *folder = folders[sfx->next_folder++];
            char native[NATIVE_PATH_SIZE];
            const int length = snprintf(native, sizeof(native), "%s/%s", files->root, folder);
            if (length <= 0 || (size_t)length >= sizeof(native)) continue;
            sfx->directory = sceIoDopen(native);
            if (sfx->directory < 0) continue;
        }
        SceIoDirent entry = {0};
        if (sceIoDread(sfx->directory, &entry) <= 0) {
            sceIoDclose(sfx->directory);
            sfx->directory = -1;
            continue;
        }
        const size_t length = strlen(entry.d_name);
        if (!SCE_S_ISREG(entry.d_stat.st_mode) || entry.d_stat.st_size <= 0
            || entry.d_stat.st_size > RACE_SFX_FILE_LIMIT || entry.d_stat.st_size > RACE_SFX_BUDGET - sfx->loaded_bytes
            || length <= sizeof(effect_prefix) - 1 + 4 || strchr(entry.d_name, '/') || strchr(entry.d_name, '\\')
            || !match_name(entry.d_name, effect_prefix, sizeof(effect_prefix) - 1)
            || !match_name(entry.d_name + length - 4, ".wav", 4)) continue;
        const uint64_t began = sceKernelGetSystemTimeWide();
        const uint32_t bytes = (uint32_t)entry.d_stat.st_size;
        if (load_race_sfx(&sfx->waves[slot], files->root, folders[sfx->next_folder - 1], entry.d_name, bytes)) {
            sfx->loaded_bytes += bytes;
            atomic_store_explicit(&sfx->published, slot + 1, memory_order_release);
        } else ++sfx->errors;
        const uint64_t elapsed = sceKernelGetSystemTimeWide() - began;
        sfx->loader_us += elapsed;
        if (elapsed > sfx->longest_us) sfx->longest_us = elapsed;
        return true;
    }
}

static const Win32CachedAsset *resident_race_sfx(Win32Files *files, const char *native)
{
    Win32RaceSfx *sfx = files->race_sfx;
    if (!sfx) return NULL;
    const unsigned count = atomic_load_explicit(&sfx->published, memory_order_acquire);
    const size_t length = strlen(native);
    for (unsigned index = 0; index < count; ++index) {
        const Win32CachedAsset *wave = &sfx->waves[index];
        if (strlen(wave->path) == length && match_name(wave->path, native, length)) return wave;
    }
    return NULL;
}

void win32_files_report_race_sfx(const Win32Files *files, FILE *log)
{
    const Win32RaceSfx *sfx = files->race_sfx;
    if (!sfx) return;
    fprintf(log, "race_sfx_cache files=%u bytes=%u loader_us=%" PRIu64 " longest_us=%" PRIu64
        " errors=%u opens=%u pcm_bytes=%u\n", atomic_load_explicit(&sfx->published, memory_order_acquire),
        sfx->loaded_bytes, sfx->loader_us, sfx->longest_us, sfx->errors, sfx->hits, sfx->copied_bytes);
}

static bool find_component(char *native, size_t parent_length, const char *component, size_t length)
{
    SceIoStat status;
    memcpy(native + parent_length + 1, component, length);
    native[parent_length] = '/';
    native[parent_length + 1 + length] = '\0';
    if (sceIoGetstat(native, &status) >= 0) {
        return true;
    }
    native[parent_length] = '\0';
    SceUID directory = sceIoDopen(native);
    if (directory < 0) {
        return false;
    }
    SceIoDirent entry = {0};
    bool found = false;
    while (sceIoDread(directory, &entry) > 0) {
        if (strlen(entry.d_name) == length && match_name(entry.d_name, component, length)) {
            native[parent_length] = '/';
            memcpy(native + parent_length + 1, entry.d_name, length + 1);
            found = true;
            break;
        }
    }
    sceIoDclose(directory);
    return found;
}

static uint32_t resolve_path(const Win32Files *files, const char *guest, char native[NATIVE_PATH_SIZE])
{
    const char *cursor = guest;
    if (strlen(cursor) >= 9 && match_name(cursor, "C:/Racer/", 9)) {
        cursor += 9;
    } else if (files->media_present && strlen(cursor) >= 3 && match_name(cursor, "D:/", 3)) {
        cursor += 3;
    }
    if (*cursor == '/' || strchr(cursor, ':') != NULL) {
        return WIN32_ERROR_ACCESS_DENIED;
    }
    while (cursor[0] == '.' && cursor[1] == '/') {
        cursor += 2;
    }
    // FAT normally resolves the entire path and its case in one lookup.
    if (*cursor != '\0' && strcmp(cursor, ".") != 0 && strstr(cursor, "..") == NULL) {
        int size = snprintf(native, NATIVE_PATH_SIZE, "%s/%s", files->root, cursor);
        if (size < 0 || size >= NATIVE_PATH_SIZE) {
            return WIN32_ERROR_INVALID_PARAMETER;
        }
        SceIoStat status;
        if (sceIoGetstat(native, &status) >= 0) {
            return 0;
        }
        if (files->wav_case_insensitive && strlen(cursor) >= 10 && match_name(cursor, "data/wavs/", 10)) {
            return WIN32_ERROR_FILE_NOT_FOUND;
        }
    }
    size_t root_length = strlen(files->root);
    size_t length = root_length;
    memcpy(native, files->root, length + 1);
    while (*cursor != '\0') {
        const char *end = strchr(cursor, '/');
        size_t component = end == NULL ? strlen(cursor) : (size_t)(end - cursor);
        if (component == 2 && cursor[0] == '.' && cursor[1] == '.') {
            if (length == root_length) {
                return WIN32_ERROR_ACCESS_DENIED;
            }
            *strrchr(native, '/') = '\0';
            length = strlen(native);
        } else if (component != 0 && (component != 1 || cursor[0] != '.')) {
            if (length + component + 2 > NATIVE_PATH_SIZE) {
                return WIN32_ERROR_INVALID_PARAMETER;
            }
            if (!find_component(native, length, cursor, component)) {
                return WIN32_ERROR_FILE_NOT_FOUND;
            }
            length += component + 1;
        }
        cursor = end == NULL ? cursor + component : end + 1;
    }
    return length == root_length ? WIN32_ERROR_ACCESS_DENIED : 0;
}

enum { WAVE_CACHE_LIMIT = 4096, WAVE_CACHE_SCHEMA = 2, WAVE_HEADER_BYTES = 44 };

typedef struct {
    char name[96];
    Win32WaveInfo wave;
} WaveCacheEntry;

struct Win32WaveCache {
    uint64_t fingerprint;
    unsigned count, loaded, reused, learned, derived, checked, mismatches;
    WaveCacheEntry entries[WAVE_CACHE_LIMIT];
};

typedef struct {
    uint64_t fingerprint, checksum;
    uint32_t schema, count;
} WaveCacheHeader;

// 10.27: every WAV of the GOG release is 16 bit PCM behind a 44 byte header; rate and channels follow from the folder, the length
// from the file size. Opening all of them on the first start took 45 to 97 s. content: sum over the files of the hash of the
// lower-case path with its NUL and the 32 bit size. A folder with any other file, name or size is read as before.
static const struct {
    const char *path;
    uint32_t rate, stereo, count;
    uint64_t content;
} wave_dirs[] = {
    {"data/wavs/11K", 11025, 0, 257, UINT64_C(0x236e04a1df093291)},
    {"data/wavs/11K/Voice", 11025, 0, 956, UINT64_C(0x478afb2c59d4cd56)},
    {"data/wavs/22K", 22050, 0, 257, UINT64_C(0x542b2095a028c127)},
    {"data/wavs/22K/Voice", 22050, 0, 985, UINT64_C(0xc9ff79a9df16d323)},
    {"data/wavs/Music", 22050, 1, 24, UINT64_C(0xdb405afcc7509be7)},
};
static const char wave_cache_path[] = "ux0:/data/SW_RACER/wave-headers.bin";
static const char wave_cache_temp[] = "ux0:/data/SW_RACER/wave-headers.tmp";

static uint64_t wave_hash(uint64_t hash, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * UINT64_C(1099511628211);
    return hash;
}

static bool wave_inventory(const Win32Files *files, Win32WaveCache *cache)
{
    uint64_t hash = wave_hash(UINT64_C(14695981039346656037), files->root, strlen(files->root) + 1);
    for (unsigned i = 0; i < sizeof(wave_dirs) / sizeof(wave_dirs[0]); ++i) {
        char path[NATIVE_PATH_SIZE];
        snprintf(path, sizeof(path), "%s/%s", files->root, wave_dirs[i].path);
        hash = wave_hash(hash, wave_dirs[i].path, strlen(wave_dirs[i].path) + 1);
        const unsigned first = cache->count;
        uint64_t content = 0;
        const SceUID dir = sceIoDopen(path);
        if ((uint32_t)dir == UINT32_C(0x80010002)) continue;
        if (dir < 0) return false;
        SceIoDirent entry = {0};
        int status;
        while ((status = sceIoDread(dir, &entry)) > 0) {
            const size_t n = strnlen(entry.d_name, sizeof(entry.d_name));
            if (!SCE_S_ISREG(entry.d_stat.st_mode) || n < 4 || !match_name(entry.d_name + n - 4, ".wav", 4)
                || !strncmp(entry.d_name, "._", 2)) continue;
            const size_t prefix = strlen(wave_dirs[i].path);
            if (prefix + 1 + n >= sizeof(cache->entries[0].name)) continue;
            if (cache->count == WAVE_CACHE_LIMIT) {
                sceIoDclose(dir);
                return false;
            }
            WaveCacheEntry *const wave = &cache->entries[cache->count++];
            char *name = wave->name;
            memcpy(name, wave_dirs[i].path, prefix);
            name[prefix] = '/';
            memcpy(name + prefix + 1, entry.d_name, n);
            for (size_t j = 0; name[j]; ++j) name[j] = (char)fold_ascii((unsigned char)name[j]);
            const uint32_t size = (uint32_t)entry.d_stat.st_size;
            content += wave_hash(wave_hash(UINT64_C(14695981039346656037), name, prefix + 1 + n + 1), &size, sizeof(size));
            wave->wave = (Win32WaveInfo){.rate = wave_dirs[i].rate, .bits = 16, .stereo = wave_dirs[i].stereo,
                .offset = WAVE_HEADER_BYTES, .bytes = size - WAVE_HEADER_BYTES};
            hash = wave_hash(hash, entry.d_name, n);
            hash = wave_hash(hash, &entry.d_stat.st_size, sizeof(entry.d_stat.st_size));
            hash = wave_hash(hash, &entry.d_stat.st_mtime, sizeof(entry.d_stat.st_mtime));
        }
        sceIoDclose(dir);
        if (status < 0) return false;
        const unsigned found = cache->count - first;
        if (!files->wave_headers_read && found == wave_dirs[i].count && content == wave_dirs[i].content) {
            cache->derived += found;
        } else {
            for (unsigned j = first; j < cache->count; ++j) cache->entries[j].wave = (Win32WaveInfo){0};
        }
    }
    cache->fingerprint = hash;
    return true;
}

static int compare_wave_entries(const void *left, const void *right)
{
    return strcmp(((const WaveCacheEntry *)left)->name, ((const WaveCacheEntry *)right)->name);
}

static Win32WaveCache *wave_cache_for(Win32Files *files)
{
    if (files->tried_wave_cache) return files->wave_cache;
    files->tried_wave_cache = true;
    Win32WaveCache *cache = calloc(1, sizeof(*cache));
    if (!cache) return NULL;
    if (!wave_inventory(files, cache)) {
        free(cache);
        return NULL;
    }
    files->wave_cache = cache;
    qsort(cache->entries, cache->count, sizeof(cache->entries[0]), compare_wave_entries);

    FILE *file = fopen(wave_cache_path, "rb");
    if (!file) return cache;
    WaveCacheHeader header;
    if (fread(&header, sizeof(header), 1, file) == 1 && header.schema == WAVE_CACHE_SCHEMA
        && header.fingerprint == cache->fingerprint && header.count == cache->count) {
        const size_t size = cache->count * sizeof(cache->entries[0]);
        WaveCacheEntry *saved = malloc(size);
        if (saved && fread(saved, 1, size, file) == size && wave_hash(cache->fingerprint, saved, size) == header.checksum) {
            for (unsigned i = 0; i < cache->count; ++i) {
                if (!memcmp(cache->entries[i].name, saved[i].name, sizeof(saved[i].name)) && saved[i].wave.bytes) {
                    // A list from before 10.27 holds what the game itself read: it checks the derived values and wins.
                    if (cache->entries[i].wave.bytes) {
                        ++cache->checked;
                        cache->mismatches += memcmp(&cache->entries[i].wave, &saved[i].wave, sizeof(saved[i].wave)) != 0;
                    } else ++cache->loaded;
                    cache->entries[i].wave = saved[i].wave;
                }
            }
        }
        free(saved);
    }
    fclose(file);
    return cache;
}

void win32_files_save_wave_cache(Win32Files *files, FILE *log)
{
    Win32WaveCache *cache = files->wave_cache;
    if (!cache) {
        if (files->tried_wave_cache) fputs("wave_header_cache=unavailable\n", log);
        return;
    }
    bool saved = false;
    if (cache->learned) {
        FILE *file = fopen(wave_cache_temp, "wb");
        if (file) {
            const WaveCacheHeader header = {.fingerprint = cache->fingerprint, .schema = WAVE_CACHE_SCHEMA,
                .count = cache->count,
                .checksum = wave_hash(cache->fingerprint, cache->entries, cache->count * sizeof(cache->entries[0]))};
            saved = fwrite(&header, sizeof(header), 1, file) == 1
                && fwrite(cache->entries, sizeof(cache->entries[0]), cache->count, file) == cache->count;
            if (fclose(file)) saved = false;
            if (saved) {
                sceIoRemove(wave_cache_path);
                saved = sceIoRename(wave_cache_temp, wave_cache_path) == 0;
            }
            if (!saved) sceIoRemove(wave_cache_temp);
        }
    }
    fprintf(log, "wave_header_cache loaded=%u reused=%u saved=%u derived=%u checked=%u mismatches=%u\n", cache->loaded,
        cache->reused, saved ? cache->loaded + cache->learned : 0, cache->derived, cache->checked, cache->mismatches);
}

static Win32WaveProbe lookup_wave(Win32Files *files, const char *guest, bool create,
    WaveCacheEntry **entry, const char **path)
{
    if (!files->wav_case_insensitive || (!create && !files->wave_cache)) return WIN32_WAVE_FALLBACK;
    const char *relative = guest;
    if (strlen(relative) >= 3 && match_name(relative, "D:/", 3) && files->media_present) relative += 3;
    while (relative[0] == '.' && relative[1] == '/') relative += 2;
    const size_t length = strlen(relative);
    if (length < 15 || !match_name(relative, "data/wavs/", 10) || !match_name(relative + length - 4, ".wav", 4)
        || strstr(relative, "..") || strchr(relative, ':')) return WIN32_WAVE_FALLBACK;
    WaveCacheEntry key = {0};
    Win32WaveCache *cache = NULL;
    const char *separator = strrchr(relative, '/');
    if (!strncmp(separator + 1, "._", 2)) return WIN32_WAVE_FALLBACK;
    const size_t parent = (size_t)(separator - relative);
    for (unsigned i = 0; length < sizeof(key.name) && i < sizeof(wave_dirs) / sizeof(wave_dirs[0]); ++i) {
        if (parent == strlen(wave_dirs[i].path) && match_name(relative, wave_dirs[i].path, parent)) {
            cache = create ? wave_cache_for(files) : files->wave_cache;
            break;
        }
    }
    if (!cache) return WIN32_WAVE_FALLBACK;
    for (size_t i = 0; i < length; ++i) key.name[i] = (char)fold_ascii((unsigned char)relative[i]);
    WaveCacheEntry *found = bsearch(&key, cache->entries, cache->count, sizeof(*found), compare_wave_entries);
    if (entry) *entry = found;
    if (path) *path = relative;
    return found ? WIN32_WAVE_READY : WIN32_WAVE_MISSING;
}

bool win32_file_voice_path(uc_engine *uc, Win32Files *files, uint32_t guest_path,
    uint32_t offset, uint32_t size, char native[NATIVE_PATH_SIZE])
{
    char guest[NATIVE_PATH_SIZE];
    const char *relative;
    WaveCacheEntry *entry;
    if (!read_guest_path(uc, guest_path, guest, sizeof(guest))
        || lookup_wave(files, guest, false, &entry, &relative) != WIN32_WAVE_READY
        || !size || entry->wave.bytes != size || entry->wave.offset != offset) return false;
    const char *basename = strrchr(relative, '/');
    static const char voice_dir[] = "/Voice";
    const size_t suffix = sizeof(voice_dir) - 1;
    // 11.03 (Punkt 58): in a race every registered, not streamed wave goes to the loader, effects as well. Slim 11.02 stood
    // 582 ms on Executioner when the monster's growl (sfx_vox_mott_growl_01.wav, 110 KB) was opened and read in the race
    // thread; other first loads took 50 to 180 ms per picture. The sound starts once it is read instead of stopping the picture.
    if (!files->async_effects
        && ((size_t)(basename - relative) < suffix || !match_name(basename - suffix, voice_dir, suffix))) return false;
    const int length = snprintf(native, NATIVE_PATH_SIZE, "%s/%s", files->root, relative);
    return length > 0 && length < NATIVE_PATH_SIZE;
}

Win32WaveProbe win32_file_probe_wave(uc_engine *uc, Win32Files *files, uint32_t path, Win32WaveInfo *info, Win32WaveInfo **pending)
{
    char guest[NATIVE_PATH_SIZE];
    *pending = NULL;
    if (!files->wav_case_insensitive || !read_guest_path(uc, path, guest, sizeof(guest))) return WIN32_WAVE_FALLBACK;
    WaveCacheEntry *entry;
    const Win32WaveProbe result = lookup_wave(files, guest, true, &entry, NULL);
    if (result != WIN32_WAVE_READY) return result;
    if (!entry->wave.bytes) {
        *pending = &entry->wave;
        return WIN32_WAVE_FALLBACK;
    }
    ++files->wave_cache->reused;
    *info = entry->wave;
    return WIN32_WAVE_READY;
}

// 11.43: a sound in the folders of a list "a;b;c", in its order, as swrSound_RegisterSound searches them. missing: folders without it.
// WIN32_WAVE_FALLBACK: the list of the port does not decide it (another release, an unknown folder), the game has to open the files.
Win32WaveProbe win32_file_search_wave(Win32Files *files, const char *folders, const char *name, Win32WaveInfo *info, unsigned *missing)
{
    enum { FOLDER = 127 };  // the game copies no more of a folder
    *missing = 0;
    if (!files->wav_case_insensitive) return WIN32_WAVE_FALLBACK;
    while (*folders) {
        folders += strspn(folders, ";");
        const size_t length = strcspn(folders, ";");
        char guest[NATIVE_PATH_SIZE];
        const int path = length && length <= FOLDER ? snprintf(guest, sizeof(guest), "%.*s/%s", (int)length, folders, name) : 0;
        if (path <= 0 || (size_t)path >= sizeof(guest)) return WIN32_WAVE_FALLBACK;
        for (char *c = guest; *c; ++c) if (*c == '\\') *c = '/';
        WaveCacheEntry *entry;
        const Win32WaveProbe result = lookup_wave(files, guest, true, &entry, NULL);
        if (result == WIN32_WAVE_FALLBACK || (result == WIN32_WAVE_READY && !entry->wave.bytes)) return WIN32_WAVE_FALLBACK;
        if (result == WIN32_WAVE_READY) {
            ++files->wave_cache->reused;
            *info = entry->wave;
            return WIN32_WAVE_READY;
        }
        ++*missing;
        folders += length;
    }
    return WIN32_WAVE_MISSING;
}

void win32_file_remember_wave(Win32Files *files, Win32WaveInfo *pending, const Win32WaveInfo *info)
{
    if (info->bytes && !pending->bytes) {
        *pending = *info;
        ++files->wave_cache->learned;
    }
}

static bool save_path(const Win32Files *files, const char *guest, char native[NATIVE_PATH_SIZE])
{
    const char *cursor = guest;
    if (strlen(cursor) >= 9 && match_name(cursor, "C:/Racer/", 9)) {
        cursor += 9;
    }
    if (*cursor == '/' || strchr(cursor, ':') != NULL) {
        return false;
    }
    const size_t root_length = strlen(files->save_root);
    size_t length = root_length;
    memcpy(native, files->save_root, root_length + 1);
    while (*cursor != '\0') {
        const char *end = strchr(cursor, '/');
        size_t component = end == NULL ? strlen(cursor) : (size_t)(end - cursor);
        if (component == 2 && cursor[0] == '.' && cursor[1] == '.') {
            return false;
        }
        if (component != 0 && (component != 1 || cursor[0] != '.')) {
            if (length + component + 2 > NATIVE_PATH_SIZE) {
                return false;
            }
            native[length++] = '/';
            for (size_t i = 0; i < component; ++i) {
                unsigned char ch = (unsigned char)cursor[i];
                if (ch < 32) {
                    return false;
                }
                native[length++] = (char)fold_ascii(ch);
            }
            native[length] = '\0';
        }
        cursor = end == NULL ? cursor + component : end + 1;
    }
    const char *relative = native + root_length;
    return strcmp(relative, "/data/config") == 0 || strncmp(relative, "/data/config/", 13) == 0
        || strcmp(relative, "/data/player") == 0 || strncmp(relative, "/data/player/", 13) == 0;
}

static bool search_matches(const char *name, const char *pattern)
{
    if (strcmp(pattern, "*.*") == 0) {
        return true;
    }
    const char *restart = NULL, *wildcard = NULL;
    while (*name != '\0') {
        if (*pattern == '*') {
            wildcard = ++pattern;
            restart = name;
        } else if (*pattern == '?' || fold_ascii((unsigned char)*name) == fold_ascii((unsigned char)*pattern)) {
            ++name;
            ++pattern;
        } else if (wildcard != NULL) {
            pattern = wildcard;
            name = ++restart;
        } else {
            return false;
        }
    }
    while (*pattern == '*') {
        ++pattern;
    }
    return *pattern == '\0';
}

static bool search_shadowed(const Win32FileSearch *search, const char *name)
{
    if (search->overlay[0] == '\0') {
        return false;
    }
    char path[NATIVE_PATH_SIZE];
    SceIoStat status;
    int length = snprintf(path, sizeof(path), "%s/%s", search->overlay, name);
    return length > 0 && length < NATIVE_PATH_SIZE && sceIoGetstat(path, &status) >= 0;
}

static void file_time(uint32_t dest[2], const SceDateTime *datetime)
{
    SceUInt64 value;
    if (sceRtcGetWin32FileTime(datetime, &value) >= 0) {
        dest[0] = (uint32_t)value;
        dest[1] = (uint32_t)(value >> 32);
    }
}

static uint32_t convert_file_time(uc_engine *uc, Win32FileCall call, const uint32_t *args, uint32_t *error)
{
    SceUInt64 value;
    SceDateTime date;
    if (args[0] == 0 || args[1] == 0 || uc_mem_read(uc, args[0], &value, sizeof(value)) != UC_ERR_OK
        || sceRtcSetWin32FileTime(&date, value) < 0) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return 0;
    }
    if (call == WIN32_FILES_TIME_LOCAL) {
        SceRtcTick utc, local;
        uint32_t fractional_tick = value % 10;
        if (sceRtcGetTick(&date, &utc) >= 0 && sceRtcConvertUtcToLocalTime(&utc, &local) >= 0
            && sceRtcSetTick(&date, &local) >= 0 && sceRtcGetWin32FileTime(&date, &value) >= 0) {
            value += fractional_tick;
            if (uc_mem_write(uc, args[1], &value, sizeof(value)) == UC_ERR_OK) {
                return 1;
            }
        }
    } else {
        const uint16_t system_time[] = {date.year, date.month,
            (uint16_t)sceRtcGetDayOfWeek(date.year, date.month, date.day), date.day, date.hour,
            date.minute, date.second, (uint16_t)(date.microsecond / 1000)};
        if (uc_mem_write(uc, args[1], system_time, sizeof(system_time)) == UC_ERR_OK) {
            return 1;
        }
    }
    *error = WIN32_ERROR_INVALID_PARAMETER;
    return 0;
}

static uint32_t time_zone_information(uc_engine *uc, uint32_t output, uint32_t *error)
{
    struct {
        int32_t bias;
        uint16_t standard_name[32], standard_date[8];
        int32_t standard_bias;
        uint16_t daylight_name[32], daylight_date[8];
        int32_t daylight_bias;
    } zone = {0};
    _Static_assert(sizeof(zone) == 172, "TIME_ZONE_INFORMATION guest layout");
    SceRtcTick utc, local;
    if (output == 0 || sceRtcGetCurrentTick(&utc) < 0 || sceRtcConvertUtcToLocalTime(&utc, &local) < 0) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return UINT32_MAX;
    }
    // The Vita provides the effective offset. Zero transition dates describe a fixed-offset zone.
    zone.bias = (int32_t)(((int64_t)utc.tick - (int64_t)local.tick) / INT64_C(60000000));
    if (uc_mem_write(uc, output, &zone, sizeof(zone)) != UC_ERR_OK) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return UINT32_MAX;
    }
    return 0;
}

static bool find_entry(uc_engine *uc, Win32FileSearch *search, uint32_t output, uint32_t *error)
{
    int dirs[] = {search->saved, search->original};
    for (unsigned i = 0; i < 2; ++i) {
        if (dirs[i] < 0) {
            continue;
        }
        SceIoDirent entry = {0};
        int result;
        while ((result = sceIoDread(dirs[i], &entry)) > 0) {
            size_t name_length = strlen(entry.d_name);
            if (strcmp(entry.d_name, ".") == 0 || strcmp(entry.d_name, "..") == 0
                || !search_matches(entry.d_name, search->pattern) || (i == 1 && search_shadowed(search, entry.d_name))) {
                continue;
            }
            struct {
                uint32_t attributes, created[2], accessed[2], modified[2], size_high, size_low, reserved[2];
                char name[260], short_name[14];
            } data = {0};
            _Static_assert(sizeof(data) == 320, "WIN32_FIND_DATAA guest layout");
            if (name_length >= sizeof(data.name)) {
                continue;
            }
            data.attributes = SCE_S_ISDIR(entry.d_stat.st_mode) ? 0x10 : 0x80;
            uint64_t size = (uint64_t)entry.d_stat.st_size;
            data.size_high = (uint32_t)(size >> 32);
            data.size_low = (uint32_t)size;
            file_time(data.created, &entry.d_stat.st_ctime);
            file_time(data.accessed, &entry.d_stat.st_atime);
            file_time(data.modified, &entry.d_stat.st_mtime);
            memcpy(data.name, entry.d_name, name_length + 1);
            if (uc_mem_write(uc, output, &data, sizeof(data)) == UC_ERR_OK) {
                return true;
            }
            *error = WIN32_ERROR_INVALID_PARAMETER;
            return false;
        }
        if (result < 0) {
            *error = WIN32_ERROR_IO_DEVICE;
            return false;
        }
    }
    *error = WIN32_ERROR_NO_MORE_FILES;
    return false;
}

static uint32_t find_first(uc_engine *uc, Win32Files *files, FILE *log, const uint32_t *args, uint32_t *error)
{
    char guest[NATIVE_PATH_SIZE], native[NATIVE_PATH_SIZE];
    if (args[1] == 0 || !read_guest_path(uc, args[0], guest, sizeof(guest))) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return UINT32_MAX;
    }
    fprintf(log, "file_search=%s\n", guest);
    char *separator = strrchr(guest, '/');
    const char *pattern = separator != NULL ? separator + 1 : guest;
    size_t length = strlen(pattern);
    if (length == 0 || length >= sizeof(files->searches[0].pattern) || strchr(pattern, ':') != NULL) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return UINT32_MAX;
    }
    unsigned index = 0;
    while (index < WIN32_FILE_SEARCH_COUNT && (files->searches[index].saved >= 0 || files->searches[index].original >= 0)) {
        ++index;
    }
    if (index == WIN32_FILE_SEARCH_COUNT) {
        *error = WIN32_ERROR_TOO_MANY_OPEN_FILES;
        return UINT32_MAX;
    }
    Win32FileSearch *search = &files->searches[index];
    memcpy(search->pattern, pattern, length + 1);
    if (separator != NULL) {
        *separator = '\0';
    }
    if (separator == NULL || strcmp(guest, ".") == 0 || (strlen(guest) == 8 && match_name(guest, "C:/Racer", 8))) {
        search->original = sceIoDopen(files->root);
    } else if (*guest != '\0') {
        if (save_path(files, guest, search->overlay)) {
            search->saved = sceIoDopen(search->overlay);
        }
        if (search->saved < 0) {
            search->overlay[0] = '\0';
        }
        if (resolve_path(files, guest, native) == 0) {
            search->original = sceIoDopen(native);
        }
    }
    if (search->saved < 0 && search->original < 0) {
        *error = WIN32_ERROR_PATH_NOT_FOUND;
    } else if (find_entry(uc, search, args[1], error)) {
        return SEARCH_HANDLE_BASE + index;
    } else if (*error == WIN32_ERROR_NO_MORE_FILES) {
        *error = WIN32_ERROR_FILE_NOT_FOUND;
    }
    close_search(search);
    return UINT32_MAX;
}

static uint32_t continue_search(uc_engine *uc, Win32Files *files, Win32FileCall call, const uint32_t *args, uint32_t *error)
{
    uint32_t index = args[0] - SEARCH_HANDLE_BASE;
    if (index >= WIN32_FILE_SEARCH_COUNT || (files->searches[index].saved < 0 && files->searches[index].original < 0)) {
        *error = WIN32_ERROR_INVALID_HANDLE;
        return 0;
    }
    if (call == WIN32_FILES_FIND_CLOSE) {
        close_search(&files->searches[index]);
        return 1;
    }
    if (args[1] == 0) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return 0;
    }
    return find_entry(uc, &files->searches[index], args[1], error);
}

static bool ensure_save_dir(const char *path)
{
    if (sceIoMkdir(path, 0777) >= 0) {
        return true;
    }
    SceIoStat status;
    return sceIoGetstat(path, &status) >= 0 && SCE_S_ISDIR(status.st_mode);
}

static bool ensure_save_parents(const Win32Files *files, char *path)
{
    for (char *slash = path + strlen(files->root) + 1; (slash = strchr(slash, '/')) != NULL; ++slash) {
        *slash = '\0';
        bool ready = ensure_save_dir(path);
        *slash = '/';
        if (!ready) {
            return false;
        }
    }
    return true;
}

static uint32_t create_directory(uc_engine *uc, const Win32Files *files, const uint32_t *args, uint32_t *error)
{
    char guest[NATIVE_PATH_SIZE], native[NATIVE_PATH_SIZE];
    if (!read_guest_path(uc, args[0], guest, sizeof(guest)) || !save_path(files, guest, native)) {
        *error = WIN32_ERROR_ACCESS_DENIED;
        return 0;
    }
    SceIoStat status;
    if (sceIoGetstat(native, &status) >= 0) {
        *error = WIN32_ERROR_ALREADY_EXISTS;
        return 0;
    }
    if (!ensure_save_parents(files, native) || !ensure_save_dir(native)) {
        *error = WIN32_ERROR_ACCESS_DENIED;
        return 0;
    }
    return 1;
}

// "Remove Racer". Only files of the save folder can be deleted, never the installed game data.
static uint32_t delete_file(uc_engine *uc, const Win32Files *files, FILE *log, const uint32_t *args, uint32_t *error)
{
    char guest[NATIVE_PATH_SIZE], native[NATIVE_PATH_SIZE];
    if (!read_guest_path(uc, args[0], guest, sizeof(guest)) || !save_path(files, guest, native)) {
        *error = WIN32_ERROR_ACCESS_DENIED;
        return 0;
    }
    SceIoStat status;
    const bool found = sceIoGetstat(native, &status) >= 0;
    const bool deleted = found && sceIoRemove(native) >= 0;
    fprintf(log, "file_delete=%s found=%u deleted=%u\n", guest, found, deleted);
    if (!deleted) *error = found ? WIN32_ERROR_ACCESS_DENIED : WIN32_ERROR_FILE_NOT_FOUND;
    return deleted;
}

enum { VITA_CONTROL_MAP_SLACK = 128 };

static uint32_t add_vita_stick_defaults(uint8_t *bytes, uint32_t size)
{
    static const char axis_x[] = "JOYSTICK AXIS=X FUNCTION=TURN\r\n";
    static const char axis_y[] = "JOYSTICK AXIS=Y FUNCTION=PITCH\r\n";
    static const char enabled[] = "JOYSTICK ENABLED=TRUE\r\n";
    _Static_assert(sizeof(axis_x) + sizeof(axis_y) + sizeof(enabled) < VITA_CONTROL_MAP_SLACK,
        "reserve enough space for the default Vita mappings");
    if (memchr(bytes, '\0', size) != NULL) {
        return size;
    }
    bytes[size] = '\0';
    bool bound_x = false, bound_y = false;
    uint32_t insertion = size;
    char *line = (char *)bytes;
    while (*line != '\0') {
        char *start = line;
        char *end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        while (isspace((unsigned char)*line)) {
            ++line;
        }
        if (strncmp(line, "end.", 4) == 0 && (line[4] == '\0' || isspace((unsigned char)line[4]))) {
            insertion = (uint32_t)(start - (char *)bytes);
            if (end != NULL) {
                *end = '\n';
            }
            break;
        }
        // Vita layout: Cross sends Enter so it still confirms in menus; in the race Enter boosts.
        // Thrust stays on W (R button). The line keeps its length, the parser splits on spaces.
        if (strncmp(line, "KEYBOARD", 8) == 0 && strstr(line, "KEY=ENTER ") != NULL) {
            char *thrust = strstr(line, "FUNCTION=THRUST");
            if (thrust != NULL) {
                memcpy(thrust, "FUNCTION=BOOST ", sizeof("FUNCTION=THRUST") - 1);
            }
        }
        if (strncmp(line, "JOYSTICK", 8) == 0) {
            if (strstr(line, "FUNCTION=") != NULL) {
                bound_x |= strstr(line, "AXIS=X") != NULL;
                bound_y |= strstr(line, "AXIS=Y") != NULL;
            }
            char *flag = strstr(line, "ENABLED=FALSE");
            if (flag != NULL) {
                memcpy(flag, "ENABLED=TRUE ", sizeof("ENABLED=FALSE") - 1);
            }
        }
        if (end == NULL) {
            break;
        }
        *end = '\n';
        line = end + 1;
    }
    char defaults[VITA_CONTROL_MAP_SLACK];
    unsigned added = 0;
    if (insertion != 0 && bytes[insertion - 1] != '\n') {
        defaults[added++] = '\r';
        defaults[added++] = '\n';
    }
    if (!bound_x) {
        memcpy(defaults + added, axis_x, sizeof(axis_x) - 1);
        added += sizeof(axis_x) - 1;
    }
    if (!bound_y) {
        memcpy(defaults + added, axis_y, sizeof(axis_y) - 1);
        added += sizeof(axis_y) - 1;
    }
    memcpy(defaults + added, enabled, sizeof(enabled) - 1);
    added += sizeof(enabled) - 1;
    memmove(bytes + insertion + added, bytes + insertion, size - insertion);
    memcpy(bytes + insertion, defaults, added);
    return size + added;
}

// 10.27: the game reads a texture in three small pieces, each a card access of its own. Both files stay in RAM from their first open,
// in memory blocks (2.7 and 0.4 MB) outside the newlib heap, which keeps its reserve for the surfaces. The game cannot change
// them: it may only write below data/config and data/player (save_path).
static bool block_asset(const char *name)
{
    return name && (strcmp(name, "/out_textureblock.bin") == 0 || strcmp(name, "/out_splineblock.bin") == 0);
}

static uint8_t *allocate_block(uint32_t bytes, int *block)
{
    void *memory = NULL;
    const SceUID id = sceKernelAllocMemBlock("RacerFileBlock", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (bytes + 4095) & ~4095u, NULL);
    if (id < 0) return NULL;
    if (sceKernelGetMemBlockBase(id, &memory) < 0 || !memory) {
        sceKernelFreeMemBlock(id);
        return NULL;
    }
    *block = id;
    return memory;
}

const uint8_t *win32_files_default_material(uint32_t *size)
{
    if (!default_material) return NULL;
    *size = default_material->size;
    return default_material->bytes;
}

static const Win32CachedAsset *cached_asset(Win32Files *files, FILE *log, const char *path)
{
    static const char control_map[] = "/data/config/current/current_control.map";
    size_t length = strlen(path), suffix = sizeof(control_map) - 1;
    bool control_defaults = length > suffix && match_name(path + length - suffix, control_map, suffix);
    const char *name = strrchr(path, '/');
    const bool in_block = !control_defaults && !files->block_cache_off && block_asset(name);
    if (!control_defaults && !in_block
        && (name == NULL || (strcmp(name, "/default.mat") != 0 && strcmp(name, "/out_spriteblock.bin") != 0))) {
        return NULL;
    }
    for (unsigned i = 0; i < WIN32_ASSET_CACHE_COUNT; ++i) {
        Win32CachedAsset *asset = &files->assets[i];
        if (asset->bytes != NULL) {
            if (strcmp(asset->path, path) == 0) {
                ++files->cache_hits;
                return asset;
            }
            continue;
        }
        SceIoStat stat;
        if (sceIoGetstat(path, &stat) < 0 || !SCE_S_ISREG(stat.st_mode)
            || stat.st_size <= 0 || stat.st_size > MAX_CACHE_ASSET_BYTES) {
            return NULL;
        }
        uint32_t size = (uint32_t)stat.st_size;
        const uint64_t began = sceKernelGetProcessTimeWide();
        int block = 0;
        uint8_t *bytes = in_block ? allocate_block(size, &block) : malloc(size + (control_defaults ? VITA_CONTROL_MAP_SLACK : 0));
        if (bytes == NULL) {
            if (in_block) {
                files->block_cache_off = true;  // read from the card as before, do not ask again at each of the 80 opens of a load
                fprintf(log, "file_block=%s bytes=%" PRIu32 " error=memory\n", name + 1, size);
            }
            return NULL;
        }
        int fd = sceIoOpen(path, SCE_O_RDONLY, 0);
        uint32_t read = 0;
        if (fd >= 0) {
            while (read < size) {
                int chunk = sceIoRead(fd, bytes + read, size - read);
                if (chunk <= 0) {
                    break;
                }
                read += (uint32_t)chunk;
            }
            sceIoClose(fd);
        }
        if (read != size) {
            release_asset(bytes, block);
            if (in_block) {
                files->block_cache_off = true;
                fprintf(log, "file_block=%s bytes=%" PRIu32 " error=read\n", name + 1, size);
            }
            return NULL;
        }
        if (in_block) fprintf(log, "file_block=%s bytes=%" PRIu32 " us=%" PRIu64 "\n", name + 1, size,
            (uint64_t)sceKernelGetProcessTimeWide() - began);
        if (control_defaults) {
            size = add_vita_stick_defaults(bytes, size);
            fputs("controls=default_vita_joystick layout=vita_0842\n", log);
        }
        memcpy(asset->path, path, length + 1);
        asset->bytes = bytes;
        asset->size = size;
        asset->block = block;
        if (strcmp(name, "/default.mat") == 0) default_material = asset;
        return asset;
    }
    return NULL;
}

static const char *picture_name(const char *guest)
{
    static const char folder[] = "data/images/";
    while (guest[0] == '.' && guest[1] == '/') guest += 2;
    const size_t length = strlen(guest), prefix = sizeof(folder) - 1;
    return length > prefix + 4 && length - prefix < PICTURE_NAME && match_name(guest, folder, prefix)
        && match_name(guest + length - 4, ".tga", 4) && !strchr(guest + prefix, '/') ? guest + prefix : NULL;
}

static const PictureFile *find_picture(Win32PictureFiles *pictures, const char *name)
{
    for (unsigned i = 0; i < pictures->count; ++i)
        if (strcmp(pictures->files[i]->name, name) == 0) {
            ++pictures->hits;
            return pictures->files[i];
        }
    return NULL;
}

static uint8_t *picture_memory(Win32PictureFiles *pictures, uint32_t size, int *block)
{
    if (size <= PICTURE_SMALL) {
        if (!pictures->pool) pictures->pool = allocate_block(PICTURE_POOL, &pictures->pool_block);
        if (!pictures->pool || size > PICTURE_POOL - pictures->pool_used) return NULL;
        return pictures->pool + pictures->pool_used;
    }
    // The surfaces of the game take user memory when their own runs out (win32_draw.c): leave them enough.
    SceKernelFreeMemorySizeInfo info = {.size = sizeof(info)};
    if (size > PICTURE_LARGE_MOST || sceKernelGetFreeMemorySize(&info) < 0 || info.size_user < PICTURE_MEMORY_LEFT + (int)size) return NULL;
    return allocate_block(size, block);
}

// path: the file on the card, NULL: it does not exist.
static const Win32CachedAsset *keep_picture(Win32PictureFiles *pictures, const char *name, const char *path)
{
    SceIoStat stat;
    PictureFile *file = pictures->count < PICTURE_FILES ? calloc(1, sizeof(*file)) : NULL;
    if (!file || (path && (sceIoGetstat(path, &stat) < 0 || !SCE_S_ISREG(stat.st_mode) || stat.st_size <= 0
            || stat.st_size > PICTURE_LARGE_MOST))) {
        free(file);
        ++pictures->refused;
        return NULL;
    }
    strcpy(file->name, name);
    if (path) {
        const uint32_t size = (uint32_t)stat.st_size;
        uint8_t *const bytes = picture_memory(pictures, size, &file->asset.block);
        const SceUID fd = bytes ? sceIoOpen(path, SCE_O_RDONLY, 0) : -1;
        uint32_t done = 0;
        while (fd >= 0 && done < size) {
            const int got = sceIoRead(fd, bytes + done, size - done);
            if (got <= 0) break;
            done += (uint32_t)got;
        }
        if (fd >= 0) sceIoClose(fd);
        if (done != size) {
            if (file->asset.block > 0) sceKernelFreeMemBlock(file->asset.block);
            free(file);
            ++pictures->refused;
            return NULL;
        }
        file->asset.bytes = bytes;
        file->asset.size = size;
        if (size <= PICTURE_SMALL) pictures->pool_used += (size + 15) & ~15u;
        else pictures->large_bytes += size;
    } else ++pictures->missing;
    pictures->files[pictures->count++] = file;
    return path ? &file->asset : NULL;
}

// After every picture the game presents; prints once after a load that opened TGA files.
void win32_files_report_pictures(const Win32Files *files, FILE *log)
{
    Win32PictureFiles *pictures = files->pictures;
    if (!pictures || pictures->reported == pictures->count + pictures->hits + pictures->refused) return;
    pictures->reported = pictures->count + pictures->hits + pictures->refused;
    SceKernelFreeMemorySizeInfo info = {.size = sizeof(info)};
    sceKernelGetFreeMemorySize(&info);
    fprintf(log, "picture_files kept=%u missing=%u small_bytes=%" PRIu32 " large_bytes=%" PRIu32 " hits=%u refused=%u user_free=%d\n",
        pictures->count - pictures->missing, pictures->missing, pictures->pool_used, pictures->large_bytes, pictures->hits,
        pictures->refused, info.size_user);
}

static void close_pictures(Win32Files *files)
{
    Win32PictureFiles *pictures = files->pictures;
    if (!pictures) return;
    for (unsigned i = 0; i < pictures->count; ++i) {
        if (pictures->files[i]->asset.block > 0) sceKernelFreeMemBlock(pictures->files[i]->asset.block);
        free(pictures->files[i]);
    }
    if (pictures->pool) sceKernelFreeMemBlock(pictures->pool_block);
    free(pictures);
    files->pictures = NULL;
}

static const Win32CachedAsset *cached_original_path(const Win32Files *files, const char *guest)
{
    while (guest[0] == '.' && guest[1] == '/') guest += 2;
    const char *name = strrchr(guest, '/');
    if (strcmp(guest, "data/default.mat") != 0
        && (!name || name - guest != 10 || memcmp(guest, "data/lev", 8) != 0
            || !isdigit((unsigned char)guest[8]) || !isdigit((unsigned char)guest[9])
            || (strcmp(name, "/out_spriteblock.bin") != 0 && !block_asset(name)))) {
        return NULL;
    }
    const size_t root = strlen(files->root);
    for (unsigned i = 0; i < WIN32_ASSET_CACHE_COUNT; ++i) {
        const Win32CachedAsset *asset = &files->assets[i];
        if (asset->bytes && asset->path[root] == '/' && strcmp(asset->path + root + 1, guest) == 0) {
            return asset;
        }
    }
    return NULL;
}

static uint32_t open_file_path(Win32Files *files, FILE *log, const uint32_t *args, uint32_t *error,
    const char *guest, const char *indexed)
{
    char native[NATIVE_PATH_SIZE];
    bool writable = (args[1] & GENERIC_WRITE) != 0;
    bool overlay = !indexed && save_path(files, guest, native);
    SceIoStat status;
    bool exists = overlay && sceIoGetstat(native, &status) >= 0;
    int flags = SCE_O_RDONLY;
    const uint64_t began = files->benchmark_cached_paths ? sceKernelGetProcessTimeWide() : 0;
    const Win32CachedAsset *known = !overlay && !indexed && args[1] == generic_read && args[4] == OPEN_EXISTING
        ? cached_original_path(files, guest) : NULL;
    const bool compare = known && files->benchmark_cached_paths;
    const bool direct = known && (!compare || files->cached_path_calls[1] <= files->cached_path_calls[0]);
    const char *const picture = files->pictures && !files->pictures->off && !overlay && !indexed ? picture_name(guest) : NULL;
    const Win32CachedAsset *picture_asset = NULL;
    if (writable) {
        static const int dispositions[] = {
            [CREATE_NEW] = SCE_O_CREAT | SCE_O_EXCL,
            [CREATE_ALWAYS] = SCE_O_CREAT | SCE_O_TRUNC,
            [OPEN_EXISTING] = 0,
            [OPEN_ALWAYS] = SCE_O_CREAT,
            [TRUNCATE_EXISTING] = SCE_O_TRUNC,
        };
        if (!overlay || args[4] < CREATE_NEW || args[4] > TRUNCATE_EXISTING
            || !ensure_save_parents(files, native)) {
            *error = WIN32_ERROR_ACCESS_DENIED;
            return UINT32_MAX;
        }
        if (exists && args[4] == CREATE_NEW) {
            *error = WIN32_ERROR_ALREADY_EXISTS;
            return UINT32_MAX;
        }
        if (!exists && (args[4] == OPEN_EXISTING || args[4] == TRUNCATE_EXISTING)) {
            *error = WIN32_ERROR_FILE_NOT_FOUND;
            return UINT32_MAX;
        }
        flags = (args[1] & generic_read ? SCE_O_RDWR : SCE_O_WRONLY) | dispositions[args[4]];
    } else {
        if (args[1] != generic_read || args[4] != OPEN_EXISTING) {
            *error = WIN32_ERROR_ACCESS_DENIED;
            return UINT32_MAX;
        }
        const PictureFile *const kept = picture ? find_picture(files->pictures, picture) : NULL;
        if (kept && !kept->asset.bytes) {
            *error = WIN32_ERROR_FILE_NOT_FOUND;
            return UINT32_MAX;
        }
        if (kept) {
            picture_asset = &kept->asset;
        } else if (indexed) {
            snprintf(native, sizeof(native), "%s/%s", files->root, indexed);
        } else if (!exists && !direct) {
            *error = resolve_path(files, guest, native);
            if (*error == WIN32_ERROR_FILE_NOT_FOUND && picture) keep_picture(files->pictures, picture, NULL);
            if (*error != 0) {
                if (compare) ++files->cached_path_mismatches;
                return UINT32_MAX;
            }
        }
    }
    unsigned i = 0;
    while (i < WIN32_FILE_HANDLE_COUNT && (files->handles[i].native >= 0 || files->handles[i].asset != NULL)) {
        ++i;
    }
    if (i == WIN32_FILE_HANDLE_COUNT) {
        *error = WIN32_ERROR_TOO_MANY_OPEN_FILES;
        return UINT32_MAX;
    }
    const Win32CachedAsset *sound = !writable && indexed ? resident_race_sfx(files, native) : NULL;
    if (sound) {
        char *wav_path = strdup(native);
        if (wav_path) {
            files->handles[i] = (Win32File){.native = -1, .asset = sound, .wav_path = wav_path};
            ++files->race_sfx->hits;
            return FILE_HANDLE_BASE + i;
        }
    }
    if (picture && !writable && !picture_asset) picture_asset = keep_picture(files->pictures, picture, native);
    const Win32CachedAsset *asset = picture_asset ? picture_asset : direct ? known : writable || exists ? NULL
        : cached_asset(files, log, native);
    if (direct) ++files->cache_hits;
    if (compare) {
        ++files->cached_path_calls[direct];
        files->cached_path_us[direct] += sceKernelGetProcessTimeWide() - began;
        files->cached_path_mismatches += asset != known;
    }
    if (asset != NULL) {
        files->handles[i] = (Win32File){.native = -1, .asset = asset};
        return FILE_HANDLE_BASE + i;
    }
    SceUID fd = sceIoOpen(native, flags, 0666);
    if (fd < 0 && indexed) {
        *error = resolve_path(files, guest, native);
        if (*error) return UINT32_MAX;
        fd = sceIoOpen(native, flags, 0666);
    }
    if (fd < 0) {
        *error = WIN32_ERROR_ACCESS_DENIED;
        return UINT32_MAX;
    }
    files->handles[i] = (Win32File){.native = fd};
    const size_t length = strlen(native);
    if (!writable && length >= 4 && match_name(native + length - 4, ".wav", 4)) {
        files->handles[i].wav_path = strdup(native);
    }
    if (writable && exists && (args[4] == OPEN_ALWAYS || args[4] == CREATE_ALWAYS)) {
        *error = WIN32_ERROR_ALREADY_EXISTS;
    }
    return FILE_HANDLE_BASE + i;
}

static uint32_t open_file(uc_engine *uc, Win32Files *files, FILE *log, const uint32_t *args, uint32_t *error)
{
    char guest[NATIVE_PATH_SIZE];
    if (!read_guest_path(uc, args[0], guest, sizeof(guest))) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return UINT32_MAX;
    }
    fprintf(log, "file_open=%s\n", guest);
#if VITA_GOG_WORLD_CULL
    // 09.26: the vehicle selection loads each pod into memory the previous one used; the native preview cache keys
    // meshes by address and has to start over.
    if (strstr(guest, "out_modelblock.bin")) world_renderer_models_loaded();
#endif
    const bool search_index = args[1] == generic_read && args[4] == OPEN_EXISTING
        && (files->indexed_wave_opens || files->measure_wave_io);
    const char *relative = NULL;
    const uint64_t start = files->measure_wave_io ? sceKernelGetProcessTimeWide() : 0;
    const Win32WaveProbe wave = search_index ? lookup_wave(files, guest, false, NULL, &relative) : WIN32_WAVE_FALLBACK;
    uint32_t handle;
    if (files->indexed_wave_opens && wave == WIN32_WAVE_MISSING) {
        *error = WIN32_ERROR_FILE_NOT_FOUND;
        handle = UINT32_MAX;
    } else {
        handle = open_file_path(files, log, args, error, guest,
            files->indexed_wave_opens && wave == WIN32_WAVE_READY ? relative : NULL);
    }
    if (files->measure_wave_io && wave != WIN32_WAVE_FALLBACK) {
        const uint64_t elapsed = sceKernelGetProcessTimeWide() - start;
        if (handle == UINT32_MAX) {
            files->wave_io.miss_us += elapsed;
            ++files->wave_io.missed;
        } else {
            files->wave_io.open_us += elapsed;
            ++files->wave_io.opened;
        }
    }
    return handle;
}

void win32_files_report_cached_paths(const Win32Files *files, FILE *log, const char *stage)
{
    if (files->benchmark_cached_paths) {
        fprintf(log, "cached_paths stage=%s reference=%u reference_us=%" PRIu64 " direct=%u direct_us=%" PRIu64 " mismatches=%u\n",
            stage, files->cached_path_calls[0], files->cached_path_us[0],
            files->cached_path_calls[1], files->cached_path_us[1], files->cached_path_mismatches);
    }
}

void win32_files_report_wave_io(Win32Files *files, FILE *log)
{
    const Win32WaveIo *io = &files->wave_io;
    if (io->opened || io->missed || io->read_us || io->seek_us || io->bulk_loads) {
        fprintf(log, "wave_io mode=%s opened=%u missed=%u open_us=%" PRIu64 " miss_us=%" PRIu64
            " read_us=%" PRIu64 " seek_us=%" PRIu64 " bulk=%u\n", files->indexed_wave_opens ? "indexed" : "reference",
            io->opened, io->missed, io->open_us, io->miss_us, io->read_us, io->seek_us, io->bulk_loads);
        files->wave_io = (Win32WaveIo){0};
    }
}

bool win32_file_read_wave(Win32Files *files, uint32_t handle, uint32_t offset, void *bytes, uint32_t size)
{
    if (!win32_file_wav_path(files, handle)) return false;
    const Win32File *file = &files->handles[handle - FILE_HANDLE_BASE];
    if (file->asset) {
        if (offset > file->asset->size || size > file->asset->size - offset) return false;
        memcpy(bytes, file->asset->bytes + offset, size);
        if (files->race_sfx) files->race_sfx->copied_bytes += size;
        return true;
    }
    if (file->native < 0) return false;
    const uint64_t start = files->measure_wave_io ? sceKernelGetProcessTimeWide() : 0;
    uint32_t done = 0;
    while (done < size) {
        const int read = sceIoPread(file->native, (uint8_t *)bytes + done, size - done, (SceOff)offset + done);
        if (read <= 0) break;
        done += read;
    }
    if (files->measure_wave_io) {
        files->wave_io.read_us += sceKernelGetProcessTimeWide() - start;
        files->wave_io.bulk_loads += done == size;
    }
    return done == size;
}

static uint32_t read_file(uc_engine *uc, Win32File *file, const uint32_t *args, uint32_t *error)
{
    uint8_t buffer[16 * 1024];
    uint32_t done = 0;
    if (args[4] != 0 || args[3] == 0 || args[2] > UINT32_MAX - args[1]) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return 0;
    }
    if (uc_mem_write(uc, args[3], &done, sizeof(done)) != UC_ERR_OK) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return 0;
    }
    if (file->asset != NULL) {
        uint32_t position = file->position < file->asset->size ? (uint32_t)file->position : file->asset->size;
        uint32_t remaining = file->asset->size - position;
        done = args[2] < remaining ? args[2] : remaining;
        if ((done != 0 && uc_mem_write(uc, args[1], file->asset->bytes + position, done) != UC_ERR_OK)
            || uc_mem_write(uc, args[3], &done, sizeof(done)) != UC_ERR_OK) {
            *error = WIN32_ERROR_INVALID_PARAMETER;
            return 0;
        }
        file->position += done;
        return 1;
    }
    while (done < args[2]) {
        uint32_t want = args[2] - done;
        if (want > sizeof(buffer)) {
            want = sizeof(buffer);
        }
        int got = sceIoRead(file->native, buffer, want);
        if (got < 0) {
            *error = WIN32_ERROR_IO_DEVICE;
            return 0;
        }
        if (got == 0) {
            break;
        }
        if (uc_mem_write(uc, args[1] + done, buffer, (size_t)got) != UC_ERR_OK) {
            *error = WIN32_ERROR_INVALID_PARAMETER;
            return 0;
        }
        done += (uint32_t)got;
    }
    if (uc_mem_write(uc, args[3], &done, sizeof(done)) == UC_ERR_OK) {
        return 1;
    }
    *error = WIN32_ERROR_INVALID_PARAMETER;
    return 0;
}

static uint32_t seek_file(uc_engine *uc, Win32File *file, const uint32_t *args, uint32_t *error)
{
    static const int origin[] = {SCE_SEEK_SET, SCE_SEEK_CUR, SCE_SEEK_END};
    int64_t offset = (int32_t)args[1];
    int32_t high;
    if (args[3] >= sizeof(origin) / sizeof(origin[0])
        || (args[2] != 0 && uc_mem_read(uc, args[2], &high, sizeof(high)) != UC_ERR_OK)) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return UINT32_MAX;
    }
    if (args[2] != 0) {
        offset = (int64_t)high * INT64_C(0x100000000) + args[1];
    }
    SceOff position;
    if (file->asset == NULL) {
        position = sceIoLseek(file->native, offset, origin[args[3]]);
    } else {
        int64_t base = args[3] == 0 ? 0 : args[3] == 1 ? file->position : file->asset->size;
        position = offset > INT64_MAX - base || offset < -base ? -1 : base + offset;
    }
    if (position < 0 || (args[2] == 0 && position > UINT32_MAX)) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return UINT32_MAX;
    }
    high = (int32_t)((uint64_t)position >> 32);
    if (args[2] != 0 && uc_mem_write(uc, args[2], &high, sizeof(high)) != UC_ERR_OK) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return UINT32_MAX;
    }
    file->position = position;
    return (uint32_t)position;
}

static uint32_t write_file(uc_engine *uc, int fd, const uint32_t *args, uint32_t *error)
{
    uint8_t buffer[16 * 1024];
    uint32_t done = 0;
    if (args[4] != 0 || args[3] == 0 || args[2] > UINT32_MAX - args[1]
        || uc_mem_write(uc, args[3], &done, sizeof(done)) != UC_ERR_OK) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return 0;
    }
    while (done < args[2]) {
        uint32_t want = args[2] - done;
        if (want > sizeof(buffer)) {
            want = sizeof(buffer);
        }
        if (uc_mem_read(uc, args[1] + done, buffer, want) != UC_ERR_OK) {
            *error = WIN32_ERROR_INVALID_PARAMETER;
            return 0;
        }
        int bytes = sceIoWrite(fd, buffer, want);
        if (bytes <= 0) {
            *error = WIN32_ERROR_IO_DEVICE;
            return 0;
        }
        done += (uint32_t)bytes;
    }
    if (uc_mem_write(uc, args[3], &done, sizeof(done)) == UC_ERR_OK) {
        return 1;
    }
    *error = WIN32_ERROR_INVALID_PARAMETER;
    return 0;
}

static unsigned drive_type(uc_engine *uc, const Win32Files *files, uint32_t address)
{
    char path[16];
    if (address == 0) {
        return DRIVE_FIXED;
    }
    if (!read_guest_path(uc, address, path, sizeof(path)) || path[1] != ':'
        || (path[2] != '\0' && (path[2] != '/' || path[3] != '\0'))) {
        return DRIVE_NO_ROOT_DIR;
    }
    if (fold_ascii((unsigned char)path[0]) == 'c') {
        return DRIVE_FIXED;
    }
    return fold_ascii((unsigned char)path[0]) == 'd' && files->media_present ? DRIVE_CDROM : DRIVE_NO_ROOT_DIR;
}

static bool write_optional(uc_engine *uc, uint32_t address, const void *value, size_t size)
{
    return address == 0 || uc_mem_write(uc, address, value, size) == UC_ERR_OK;
}

static uint32_t volume_information(uc_engine *uc, const Win32Files *files, const uint32_t *args, uint32_t *error)
{
    if (drive_type(uc, files, args[0]) != DRIVE_CDROM) {
        *error = WIN32_ERROR_FILE_NOT_FOUND;
        return 0;
    }
    const char name[] = "racer100_0";
    const char fs[] = "CDFS";
    const uint32_t serial = 0, max_component = 255, flags = 0x80002;
    if ((args[1] != 0 && args[2] < sizeof(name)) || (args[6] != 0 && args[7] < sizeof(fs))
        || !write_optional(uc, args[1], name, sizeof(name))
        || !write_optional(uc, args[3], &serial, sizeof(serial))
        || !write_optional(uc, args[4], &max_component, sizeof(max_component))
        || !write_optional(uc, args[5], &flags, sizeof(flags))
        || !write_optional(uc, args[6], fs, sizeof(fs))) {
        *error = WIN32_ERROR_INVALID_PARAMETER;
        return 0;
    }
    return 1;
}

uint32_t win32_file_call(uc_engine *uc, Win32Files *files, FILE *log, Win32FileCall call,
    const uint32_t *args, uint32_t *error)
{
    *error = 0;
    if (call == WIN32_FILES_CREATE) {
        return open_file(uc, files, log, args, error);
    }
    if (call == WIN32_FILES_CREATE_DIRECTORY) {
        return create_directory(uc, files, args, error);
    }
    if (call == WIN32_FILES_DELETE) {
        return delete_file(uc, files, log, args, error);
    }
    if (call == WIN32_FILES_DRIVE_TYPE) {
        return drive_type(uc, files, args[0]);
    }
    if (call == WIN32_FILES_VOLUME_INFORMATION) {
        return volume_information(uc, files, args, error);
    }
    if (call == WIN32_FILES_FIND_FIRST) {
        return find_first(uc, files, log, args, error);
    }
    if (call == WIN32_FILES_FIND_NEXT || call == WIN32_FILES_FIND_CLOSE) {
        return continue_search(uc, files, call, args, error);
    }
    if (call == WIN32_FILES_TIME_LOCAL || call == WIN32_FILES_TIME_SYSTEM) {
        return convert_file_time(uc, call, args, error);
    }
    if (call == WIN32_FILES_TIME_ZONE) {
        return time_zone_information(uc, args[0], error);
    }
    if (!win32_is_file_handle(files, args[0])) {
        *error = WIN32_ERROR_INVALID_HANDLE;
        return call == WIN32_FILES_SEEK ? UINT32_MAX : 0;
    }
    Win32File *file = &files->handles[args[0] - FILE_HANDLE_BASE];
    if (call == WIN32_FILES_READ || call == WIN32_FILES_SEEK) {
        const bool measure = files->measure_wave_io && file->wav_path;
        const uint64_t start = measure ? sceKernelGetProcessTimeWide() : 0;
        const uint32_t result = call == WIN32_FILES_READ
            ? read_file(uc, file, args, error) : seek_file(uc, file, args, error);
        if (measure) {
            uint64_t *total = call == WIN32_FILES_READ ? &files->wave_io.read_us : &files->wave_io.seek_us;
            *total += sceKernelGetProcessTimeWide() - start;
        }
        return result;
    }
    if (call == WIN32_FILES_WRITE) {
        if (file->asset != NULL) {
            *error = WIN32_ERROR_ACCESS_DENIED;
            return 0;
        }
        return write_file(uc, file->native, args, error);
    }
    if (file->native >= 0 && sceIoClose(file->native) < 0) {
        *error = WIN32_ERROR_INVALID_HANDLE;
        return 0;
    }
    free(file->wav_path);
    *file = (Win32File){.native = -1};
    return 1;
}
