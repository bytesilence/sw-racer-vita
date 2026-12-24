#ifndef VITA_WIN32_REGISTRY_H
#define VITA_WIN32_REGISTRY_H

#include <stdbool.h>
#include <stdint.h>
#include <unicorn/unicorn.h>

enum { WIN32_REGISTRY_KEYS = 32, WIN32_REGISTRY_HANDLES = 16, WIN32_REGISTRY_VALUES = 64 };

typedef enum {
    WIN32_REGISTRY_CREATE = 1,
    WIN32_REGISTRY_OPEN,
    WIN32_REGISTRY_QUERY,
    WIN32_REGISTRY_SET,
    WIN32_REGISTRY_CLOSE,
} Win32RegistryCall;

typedef struct {
    uint32_t root;
    char name[256];
} Win32RegistryKey;

typedef struct {
    bool used;
    unsigned key;
    uint32_t type;
    uint32_t size;
    char name[64];
    uint8_t bytes[256];
} Win32RegistryValue;

typedef struct {
    Win32RegistryKey keys[WIN32_REGISTRY_KEYS];
    unsigned handles[WIN32_REGISTRY_HANDLES];
    Win32RegistryValue values[WIN32_REGISTRY_VALUES];
} Win32Registry;

uint32_t win32_registry_call(uc_engine *uc, Win32Registry *registry, Win32RegistryCall call,
    const uint32_t *args);
void win32_registry_mount_game_media(Win32Registry *registry);

#endif
