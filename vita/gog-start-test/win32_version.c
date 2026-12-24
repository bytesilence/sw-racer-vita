#include "win32_version.h"
#include "win32_nls.h"

#include <stdbool.h>
#include <string.h>

static uint16_t u16(const uint8_t *bytes)
{
    return (uint16_t)(bytes[0] | (uint16_t)bytes[1] << 8);
}

static uint32_t u32(const uint8_t *bytes)
{
    return u16(bytes) | (uint32_t)u16(bytes + 2) << 16;
}

static uint32_t directory_entry(const uint8_t *table, uint32_t size, uint32_t offset, uint32_t preferred)
{
    if (offset > size || size - offset < 16) {
        return 0;
    }
    const uint8_t *dir = table + offset;
    unsigned count = u16(dir + 12) + u16(dir + 14);
    if (count > (size - offset - 16) / 8) {
        return 0;
    }
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t *entry = dir + 16 + 8 * i;
        if (preferred == UINT32_MAX || u32(entry) == preferred) {
            return u32(entry + 4);
        }
    }
    return 0;
}

void win32_version_init(Win32VersionInfo *version, const uint8_t *image, size_t size)
{
    if (size < 0x40) {
        return;
    }
    size_t pe = u32(image + 0x3c);
    if (pe > size || size - pe < 144 || u32(image + pe + 24 + 92) < 3) {
        return;
    }
    uint32_t directory = u32(image + pe + 24 + 112);
    uint32_t bytes = u32(image + pe + 24 + 116);
    if (directory == 0 || directory > size || bytes > size - directory) {
        return;
    }
    const uint8_t *table = image + directory;
    const uint32_t subdirectory = UINT32_C(0x80000000);
    uint32_t kind = directory_entry(table, bytes, 0, 16);
    if (!(kind & subdirectory)) {
        return;
    }
    uint32_t name = directory_entry(table, bytes, kind & ~subdirectory, UINT32_MAX);
    if (!(name & subdirectory)) {
        return;
    }
    uint32_t language = directory_entry(table, bytes, name & ~subdirectory, UINT32_MAX);
    if (language == 0 || language > bytes || bytes - language < 16) {
        return;
    }
    uint32_t rva = u32(table + language);
    uint32_t length = u32(table + language + 4);
    if (rva <= size && length >= 6 && length <= UINT16_MAX && length <= size - rva) {
        version->resource = image + rva;
        version->size = length;
    }
}

static bool read_ansi(uc_engine *uc, uint32_t address, char *output, size_t size)
{
    if (address == 0) {
        return false;
    }
    for (size_t i = 0; i < size; ++i) {
        if (uc_mem_read(uc, (uint64_t)address + i, &output[i], 1) != UC_ERR_OK) {
            return false;
        }
        if (output[i] == '\0') {
            return true;
        }
        if (output[i] >= 'A' && output[i] <= 'Z') {
            output[i] += 'a' - 'A';
        }
    }
    return false;
}

static uint32_t align_four(uint32_t offset)
{
    return (offset + 3) & ~UINT32_C(3);
}

typedef struct {
    uint32_t end;
    uint32_t value;
    uint32_t count;
    uint32_t children;
    bool text;
} VersionBlock;

static bool read_block(const uint8_t *data, uint32_t offset, uint32_t limit, VersionBlock *block)
{
    if (offset > limit || limit - offset < 8) {
        return false;
    }
    uint32_t length = u16(data + offset);
    if (length < 8 || length > limit - offset) {
        return false;
    }
    block->end = offset + length;
    block->count = u16(data + offset + 2);
    block->text = u16(data + offset + 4) == 1;
    uint32_t key = offset + 6;
    while (key + 2 <= block->end && u16(data + key) != 0) {
        key += 2;
    }
    if (key + 2 > block->end) {
        return false;
    }
    block->value = align_four(key + 2);
    uint32_t bytes = block->count * (block->text ? 2 : 1);
    block->children = align_four(block->value + bytes);
    return block->value <= block->end && bytes <= block->end - block->value;
}

static bool key_matches(const uint8_t *data, uint32_t offset, uint32_t limit, const char *key, size_t length)
{
    if (2 * (length + 1) > limit - offset) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        uint16_t ch = u16(data + offset + 2 * i);
        if (ch >= 'A' && ch <= 'Z') {
            ch += 'a' - 'A';
        }
        if (ch != (unsigned char)key[i]) {
            return false;
        }
    }
    return u16(data + offset + 2 * length) == 0;
}

static bool find_block(const Win32VersionInfo *version, const char *path, VersionBlock *block)
{
    const uint8_t *data = version->resource;
    if (*path++ != '\\' || !read_block(data, 0, version->size, block)) {
        return false;
    }
    while (*path != '\0') {
        const char *slash = strchr(path, '\\');
        size_t length = slash == NULL ? strlen(path) : (size_t)(slash - path);
        uint32_t limit = block->end;
        bool found = false;
        for (uint32_t offset = block->children; offset < limit; offset = align_four(block->end)) {
            if (!read_block(data, offset, limit, block)) {
                return false;
            }
            if (key_matches(data, offset + 6, block->end, path, length)) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
        path += length + (slash != NULL);
    }
    return true;
}

uint32_t win32_version_call(uc_engine *uc, Win32VersionInfo *version, Win32VersionCall call,
    const uint32_t *args)
{
    char name[128];
    if (version->size == 0) {
        return 0;
    }
    if (call != WIN32_VERSION_QUERY) {
        if (!read_ansi(uc, args[0], name, sizeof(name))
            || (strcmp(name, "swep1rcr.exe") != 0 && strcmp(name, "c:\\racer\\swep1rcr.exe") != 0)) {
            return 0;
        }
    }
    if (call == WIN32_VERSION_SIZE) {
        uint32_t unused = 0;
        if (args[1] != 0 && uc_mem_write(uc, args[1], &unused, sizeof(unused)) != UC_ERR_OK) {
            return 0;
        }
        // Reserve room for VerQueryValueA to return ANSI text inside the caller's buffer.
        return 2 * version->size;
    }
    if (call == WIN32_VERSION_READ) {
        if (args[2] < 2 * version->size || args[3] == 0
            || args[3] > UINT32_MAX - args[2]
            || uc_mem_write(uc, args[3], version->resource, version->size) != UC_ERR_OK) {
            return 0;
        }
        version->guest_buffer = args[3];
        return 1;
    }
    VersionBlock block;
    if (version->guest_buffer == 0 || args[0] != version->guest_buffer || args[2] == 0 || args[3] == 0
        || !read_ansi(uc, args[1], name, sizeof(name)) || !find_block(version, name, &block)) {
        return 0;
    }
    uint32_t address = args[0] + block.value, length = block.count;
    if (block.text && length != 0) {
        uint32_t scratch = args[0] + version->size;
        const uint32_t conversion[] = {WIN32_ANSI_CODEPAGE, 0, address, length, scratch, version->size, 0, 0};
        length = win32_wide_to_multibyte(uc, conversion);
        if (length == 0) {
            return 0;
        }
        address = scratch;
    }
    return uc_mem_write(uc, args[2], &address, sizeof(address)) == UC_ERR_OK
        && uc_mem_write(uc, args[3], &length, sizeof(length)) == UC_ERR_OK;
}
