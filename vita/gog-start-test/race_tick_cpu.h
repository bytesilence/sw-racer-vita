#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void race_tick_read(uint32_t address, void *out, size_t bytes);
void race_tick_write(uint32_t address, const void *in, size_t bytes);
#if VITA_GOG_RACE_FLOW
extern bool race_tick_flow_fast;
extern bool race_tick_chain_calls;
#endif

#if VITA_GOG_RACE_PLAY
typedef struct {
    uint32_t start, size;
    uint8_t *bytes;
} RaceTickMemory;

extern RaceTickMemory race_tick_image_memory, race_tick_stack_memory, race_tick_vehicle_memory;
extern bool race_tick_inline_memory;
extern RaceTickMemory race_tick_heap_memory;
extern bool race_tick_heap_inline;
extern unsigned race_tick_heap_checks;
bool race_tick_verify_heap(uint32_t address, const void *host, size_t bytes);

#if VITA_GOG_VERIFY_VIEWPORT_MEMORY
void race_tick_verify_operand(uint32_t address, const void *host, size_t bytes, bool write);
#endif

static inline void *race_tick_scalar_address(uint32_t address, size_t bytes)
{
    const RaceTickMemory *range = address >= race_tick_stack_memory.start
        ? &race_tick_stack_memory : &race_tick_image_memory;
    const uint32_t offset = address - range->start;
    if (bytes <= range->size && offset <= range->size - bytes) return range->bytes + offset;
    if (race_tick_heap_inline) {
        const uint32_t heap_offset = address - race_tick_heap_memory.start;
        if (bytes <= race_tick_heap_memory.size && heap_offset <= race_tick_heap_memory.size - bytes) {
            void *host = race_tick_heap_memory.bytes + heap_offset;
            if (!race_tick_heap_checks || race_tick_verify_heap(address, host, bytes)) return host;
        }
    }
#ifdef RACE_TICK_VEHICLE_CODE
    const uint32_t pod_offset = address - race_tick_vehicle_memory.start;
    if (bytes <= race_tick_vehicle_memory.size && pod_offset <= race_tick_vehicle_memory.size - bytes) {
        return race_tick_vehicle_memory.bytes + pod_offset;
    }
#endif
    return NULL;
}
#endif

static inline void race_tick_read_operand(uint32_t address, void *out, size_t bytes)
{
#if VITA_GOG_RACE_PLAY
    if ((bytes == 4 || bytes == 8) && race_tick_inline_memory) {
        const void *host = race_tick_scalar_address(address, bytes);
        if (host) {
#if VITA_GOG_VERIFY_VIEWPORT_MEMORY
            race_tick_verify_operand(address, host, bytes, false);
#endif
            __builtin_memcpy(out, host, bytes);
            return;
        }
    }
#endif
    race_tick_read(address, out, bytes);
}

static inline void race_tick_write_operand(uint32_t address, const void *in, size_t bytes)
{
#if VITA_GOG_RACE_PLAY
    if ((bytes == 4 || bytes == 8) && race_tick_inline_memory) {
        void *host = race_tick_scalar_address(address, bytes);
        if (host) {
#if VITA_GOG_VERIFY_VIEWPORT_MEMORY
            race_tick_verify_operand(address, host, bytes, true);
#endif
            __builtin_memcpy(host, in, bytes);
            return;
        }
    }
#endif
    race_tick_write(address, in, bytes);
}

#include "race_tick_cpu_inherited.h"
#if VITA_GOG_RACE_PLAY
bool race_view_serial_guest_read(uint32_t address, void *value, size_t bytes);
bool race_view_serial_guest_write(uint32_t address, const void *value, size_t bytes);
#endif

static inline uint8_t view_rd8(uint32_t address)
{
#if VITA_GOG_RACE_PLAY
    uint8_t value;
    if (race_view_serial_guest_read(address, &value, sizeof(value))) return value;
#endif
    return rd8(address);
}

static inline uint16_t view_rd16(uint32_t address)
{
#if VITA_GOG_RACE_PLAY
    uint16_t value;
    if (race_view_serial_guest_read(address, &value, sizeof(value))) return value;
#endif
    return rd16(address);
}

static inline uint32_t view_rd32(uint32_t address)
{
#if VITA_GOG_RACE_PLAY
    uint32_t value;
    if (race_view_serial_guest_read(address, &value, sizeof(value))) return value;
#endif
    return rd32(address);
}

static inline void view_wr8(uint32_t address, uint8_t value)
{
#if VITA_GOG_RACE_PLAY
    if (race_view_serial_guest_write(address, &value, sizeof(value))) return;
#endif
    wr8(address, value);
}

static inline void view_wr32(uint32_t address, uint32_t value)
{
#if VITA_GOG_RACE_PLAY
    if (race_view_serial_guest_write(address, &value, sizeof(value))) return;
#endif
    wr32(address, value);
}


bool race_tick_step(CPU *c);
unsigned race_tick_vehicle_step(CPU *c, unsigned limit, unsigned entry_depth);
bool race_tick_vehicle_return(const CPU *c, unsigned entry_depth);
void race_tick_call(CPU *c, uint32_t target);
uint16_t race_tick_status(const CPU *c);
bool race_tick_divide(CPU *c, uint32_t divisor, unsigned bits, bool signed_division);

static inline bool race_tick_integer_divide(CPU *c, uint32_t divisor, unsigned bits, bool signed_division)
{
    const uint64_t radix = UINT64_C(1) << bits;
    const uint32_t mask = radix - 1;
    const uint64_t numerator = bits == 8 ? R16(c->eax)
        : ((uint64_t)(c->edx & mask) << bits) | (c->eax & mask);
    uint32_t quotient, remainder;
    divisor &= mask;
    if (signed_division) {
        const int64_t dividend = bits == 8 ? (int16_t)numerator : bits == 16 ? (int32_t)numerator : (int64_t)numerator;
        const int64_t denominator = bits == 8 ? (int8_t)divisor : bits == 16 ? (int16_t)divisor : (int32_t)divisor;
        // Return to Unicorn at this instruction to deliver the guest's divide error.
        if (denominator == 0 || (dividend == INT64_MIN && denominator == -1)) {
            return false;
        }
        const int64_t value = dividend / denominator;
        const int64_t limit = radix / 2;
        if (value < -limit || value >= limit) {
            return false;
        }
        quotient = (uint32_t)value;
        remainder = (uint32_t)(dividend - value * denominator);
    } else {
        if ((numerator >> bits) >= divisor) {
            return false;
        }
        quotient = numerator <= UINT32_MAX ? (uint32_t)numerator / divisor : numerator / divisor;
        remainder = numerator - (uint64_t)quotient * divisor;
    }
    if (bits == 8) {
        SET16(c->eax, ((remainder & mask) << 8) | (quotient & mask));
    } else {
        c->eax = (c->eax & ~mask) | (quotient & mask);
        c->edx = (c->edx & ~mask) | (remainder & mask);
    }
    return true;
}

static inline void race_tick_jump(CPU *c, uint32_t target)
{
    c->eip = target;
}

static inline void race_tick_ret(CPU *c, unsigned bytes)
{
    c->eip = pop32(c);
    c->esp += bytes;
}
