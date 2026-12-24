#pragma once

#include <stdbool.h>

// fast_memory.c: memcpy/memset below 256 bytes without the call into the system module (19. Dezember 2026, point 61).
// Set by the marker memcpy-system before the race: always the system's functions.
extern bool fast_memory_system;
