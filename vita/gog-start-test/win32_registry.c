#include "win32_registry.h"

#include <stddef.h>
#include <string.h>

enum {
    REGISTRY_HANDLE_BASE = 0x73000000,
    ERROR_SUCCESS = 0,
    ERROR_FILE_NOT_FOUND = 2,
    ERROR_INVALID_HANDLE = 6,
    ERROR_NOT_ENOUGH_MEMORY = 8,
    ERROR_INVALID_PARAMETER = 87,
    ERROR_MORE_DATA = 234,
};

static bool read_name(uc_engine *uc, uint32_t address, char *out, size_t capacity)
{
    if (address == 0) {
        *out = 0;
        return true;
    }
    for (size_t i = 0; i < capacity; ++i) {
        if (uc_mem_read(uc, (uint64_t)address + i, &out[i], 1) != UC_ERR_OK) {
            return false;
        }
        if (out[i] == '\0') {
            return true;
        }
        if (out[i] >= 'A' && out[i] <= 'Z') {
            out[i] += 'a' - 'A';
        }
    }
    return false;
}

static bool write_optional_u32(uc_engine *uc, uint32_t address, uint32_t value)
{
    return address == 0 || uc_mem_write(uc, address, &value, sizeof(value)) == UC_ERR_OK;
}

static bool predefined_key(uint32_t handle)
{
    return handle >= UINT32_C(0x80000000) && handle <= UINT32_C(0x80000003);
}

void win32_registry_mount_game_media(Win32Registry *registry)
{
    registry->keys[0] = (Win32RegistryKey){
        .root = UINT32_C(0x80000002),
        .name = "software\\lucasarts entertainment company llc\\star wars: episode i racer\\v1.0",
    };
    registry->values[0] = (Win32RegistryValue){
        .used = true, .key = 0, .type = 1, .size = 3, .name = "cd path", .bytes = "D:",
    };
}

static uint32_t acquire_key(uc_engine *uc, Win32Registry *registry, bool create, const uint32_t *args)
{
    uint32_t root = args[0];
    char name[sizeof(registry->keys[0].name)];
    if (!predefined_key(root) || !read_name(uc, args[1], name, sizeof(name))
        || args[2] != 0 || (create && args[4] > 1)) {
        return ERROR_INVALID_PARAMETER;
    }
    unsigned available = WIN32_REGISTRY_KEYS;
    unsigned key = 0;
    for (; key < WIN32_REGISTRY_KEYS; ++key) {
        if (registry->keys[key].root == root && strcmp(registry->keys[key].name, name) == 0) {
            break;
        }
        if (registry->keys[key].root == 0 && available == WIN32_REGISTRY_KEYS) {
            available = key;
        }
    }
    bool existing = key < WIN32_REGISTRY_KEYS;
    if (!existing && !create) {
        return ERROR_FILE_NOT_FOUND;
    }
    if (!existing) {
        key = available;
    }
    unsigned handle = 0;
    while (handle < WIN32_REGISTRY_HANDLES && registry->handles[handle] != 0) {
        ++handle;
    }
    if (key == WIN32_REGISTRY_KEYS || handle == WIN32_REGISTRY_HANDLES) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    uint32_t out = create ? args[7] : args[4];
    if (out == 0 || !write_optional_u32(uc, out, REGISTRY_HANDLE_BASE + handle)
        || (create && !write_optional_u32(uc, args[8], existing ? 2 : 1))) {
        return ERROR_INVALID_PARAMETER;
    }
    if (!existing) {
        registry->keys[key].root = root;
        memcpy(registry->keys[key].name, name, strlen(name) + 1);
    }
    registry->handles[handle] = key + 1;
    return ERROR_SUCCESS;
}

static uint32_t query_value(uc_engine *uc, const Win32RegistryValue *value, const uint32_t *args)
{
    uint32_t bytes;
    if (args[4] != 0 && (args[5] == 0 || uc_mem_read(uc, args[5], &bytes, sizeof(bytes)) != UC_ERR_OK)) {
        return ERROR_INVALID_PARAMETER;
    }
    if (!write_optional_u32(uc, args[3], value->type) || !write_optional_u32(uc, args[5], value->size)) {
        return ERROR_INVALID_PARAMETER;
    }
    if (args[4] != 0) {
        if (bytes < value->size) {
            return ERROR_MORE_DATA;
        }
        if (value->size != 0 && uc_mem_write(uc, args[4], value->bytes, value->size) != UC_ERR_OK) {
            return ERROR_INVALID_PARAMETER;
        }
    }
    return ERROR_SUCCESS;
}

static uint32_t handle_value(uc_engine *uc, Win32Registry *registry, unsigned key, bool set, const uint32_t *args)
{
    Win32RegistryValue *available = NULL, *value = NULL;
    char name[sizeof(registry->values[0].name)];
    if (args[2] != 0 || !read_name(uc, args[1], name, sizeof(name))) {
        return ERROR_INVALID_PARAMETER;
    }
    for (unsigned i = 0; i < WIN32_REGISTRY_VALUES; ++i) {
        Win32RegistryValue *entry = &registry->values[i];
        if (entry->used && entry->key == key && strcmp(entry->name, name) == 0) {
            value = entry;
            break;
        }
        if (!entry->used && available == NULL) {
            available = entry;
        }
    }
    if (!set) {
        return value == NULL ? ERROR_FILE_NOT_FOUND : query_value(uc, value, args);
    }
    if (value == NULL) {
        value = available;
    }
    if (value == NULL) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    Win32RegistryValue updated = {.used = true, .key = key, .type = args[3], .size = args[5]};
    if (args[5] > sizeof(updated.bytes) || (args[5] != 0
        && (args[4] == 0 || uc_mem_read(uc, args[4], updated.bytes, args[5]) != UC_ERR_OK))) {
        return ERROR_INVALID_PARAMETER;
    }
    memcpy(updated.name, name, strlen(name) + 1);
    *value = updated;
    return ERROR_SUCCESS;
}

uint32_t win32_registry_call(uc_engine *uc, Win32Registry *registry, Win32RegistryCall call,
    const uint32_t *args)
{
    if (call == WIN32_REGISTRY_CREATE || call == WIN32_REGISTRY_OPEN) {
        return acquire_key(uc, registry, call == WIN32_REGISTRY_CREATE, args);
    }
    if (call == WIN32_REGISTRY_CLOSE && predefined_key(args[0])) {
        return ERROR_SUCCESS;
    }
    uint32_t slot = args[0] - REGISTRY_HANDLE_BASE;
    if (slot >= WIN32_REGISTRY_HANDLES || registry->handles[slot] == 0) {
        return ERROR_INVALID_HANDLE;
    }
    if (call == WIN32_REGISTRY_CLOSE) {
        registry->handles[slot] = 0;
        return ERROR_SUCCESS;
    }
    return handle_value(uc, registry, registry->handles[slot] - 1, call == WIN32_REGISTRY_SET, args);
}
