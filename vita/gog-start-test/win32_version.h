#ifndef VITA_WIN32_VERSION_H
#define VITA_WIN32_VERSION_H

#include <stddef.h>
#include <stdint.h>
#include <unicorn/unicorn.h>

typedef enum {
    WIN32_VERSION_SIZE = 1,
    WIN32_VERSION_READ,
    WIN32_VERSION_QUERY,
} Win32VersionCall;

typedef struct {
    const uint8_t *resource;
    uint32_t size;
    uint32_t guest_buffer;
} Win32VersionInfo;

void win32_version_init(Win32VersionInfo *version, const uint8_t *image, size_t image_size);
uint32_t win32_version_call(uc_engine *uc, Win32VersionInfo *version, Win32VersionCall call,
    const uint32_t *args);

#endif
