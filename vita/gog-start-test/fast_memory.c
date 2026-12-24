// 19. Dezember 2026 (Punkt 61): memcpy and memset of the C library go to sceClibMemcpy/sceClibMemset in another module (veneer,
// import stub, far branch): ≈ 100 cycles per call on CPU2, also for 4 bytes (11.18, marker mesh-face-bench: memcpy of 64 bytes
// 215 ns, a guest read 180 ns, of which the copy call is most). The face loop alone makes ≈ 11 such calls per face. The link wraps
// both (CMakeLists.txt, -Wl,--wrap): small sizes are copied here, large ones still by the system. Same bytes, so the same picture.
// Marker memcpy-system: always the system's functions (comparisons in the same version).
//
// This file is compiled with -fno-tree-loop-distribute-patterns: the loops below must not turn back into memcpy/memset calls,
// which would land here again.
#include "fast_memory.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { FAST_LIMIT = 256 };

bool fast_memory_system;

void *__real_memcpy(void *destination, const void *source, size_t size);
void *__real_memset(void *destination, int value, size_t size);

void *__wrap_memcpy(void *destination, const void *source, size_t size)
{
    if (size >= FAST_LIMIT || fast_memory_system) return __real_memcpy(destination, source, size);
    uint8_t *d = destination;
    const uint8_t *s = source;
    // Word copies through __builtin_memcpy of a constant size: plain (unaligned-capable) loads and stores on ARMv7.
    while (size >= 16) {
        uint32_t a, b, c, e;
        __builtin_memcpy(&a, s, 4);
        __builtin_memcpy(&b, s + 4, 4);
        __builtin_memcpy(&c, s + 8, 4);
        __builtin_memcpy(&e, s + 12, 4);
        __builtin_memcpy(d, &a, 4);
        __builtin_memcpy(d + 4, &b, 4);
        __builtin_memcpy(d + 8, &c, 4);
        __builtin_memcpy(d + 12, &e, 4);
        d += 16;
        s += 16;
        size -= 16;
    }
    while (size >= 4) {
        uint32_t a;
        __builtin_memcpy(&a, s, 4);
        __builtin_memcpy(d, &a, 4);
        d += 4;
        s += 4;
        size -= 4;
    }
    while (size) {
        *d++ = *s++;
        --size;
    }
    return destination;
}

void *__wrap_memset(void *destination, int value, size_t size)
{
    if (size >= FAST_LIMIT || fast_memory_system) return __real_memset(destination, value, size);
    uint8_t *d = destination;
    const uint8_t byte = (uint8_t)value;
    const uint32_t word = byte * UINT32_C(0x01010101);
    while (size >= 4) {
        __builtin_memcpy(d, &word, 4);
        d += 4;
        size -= 4;
    }
    while (size) {
        *d++ = byte;
        --size;
    }
    return destination;
}
