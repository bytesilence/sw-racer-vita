#ifndef VITA_WIN32_CALLBACK_H
#define VITA_WIN32_CALLBACK_H

#include <stdint.h>

enum { WIN32_CALLBACK_ARGUMENTS = 8 };

typedef struct {
    uint32_t address;
    unsigned count;
    uint32_t args[WIN32_CALLBACK_ARGUMENTS];
    unsigned repeats;
    uint32_t first_arg_stride;
} Win32GuestCallback;

#endif
