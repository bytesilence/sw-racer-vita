// Runtime for whole-function translations (generate_native_functions.py).
//
// The instruction bodies are the race tick's lifter output. This header gives
// them a different machine: registers, flags and the x87 values a function
// pushes are locals of that function, memory is reached through a page table,
// and calls between translated functions are plain C calls. Semantics match
// race_tick_cpu.h, including the x87 status word and the CRT _ftol routine.
#pragma once

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// A third set of the translations runs on CPU2 while the game thread runs its own (point 11, 09.65): the same functions with
// their own page table, x87 state and fibers (race_native_worker.c).
#if RACE_NATIVE_WORKER
#define race_native_x87_sticky race_native_worker_x87_sticky
#define race_native_x87_control race_native_worker_x87_control
#define race_native_fault race_native_worker_fault
#define race_native_ftol_invalid race_native_worker_ftol_invalid
#define race_native_yield race_native_worker_yield
#define race_native_indirect race_native_worker_indirect
// As race_native_page, and bit 1 set for pages CPU2 may only read (the live game memory).
extern uintptr_t race_native_worker_page[1u << 20];
void race_native_worker_read_slow(uint32_t address, void *out, size_t bytes);
void race_native_worker_write_slow(uint32_t address, const void *in, size_t bytes);
#endif

// Offset from guest to host address per 4 KB guest page; 1 (bit 0) for pages
// outside the shared guest memory. Accesses that cross a page boundary take
// the slow path, since the next page may not be contiguous on the host.
extern uintptr_t race_native_page[1u << 20];
// The same for writes; 1 also for pages whose first write frame_image.c has to note (point 11, stage B).
extern uintptr_t race_native_write_page[1u << 20];
extern uint16_t race_native_x87_sticky, race_native_x87_control;

void race_native_read_slow(uint32_t address, void *out, size_t bytes);
void race_native_write_slow(uint32_t address, const void *in, size_t bytes);
// Reasons: 1 x87 stack overflow, 2 divide fault, 3 jump table index,
// 4 private view operand in a shadow run, 5 unknown call slot target,
// 8 loop budget and 9 call depth of a shadow run, 20/21 hand-over in a shadow
// run, 22 hand-over outside a fiber.
__attribute__((noreturn)) void race_native_fault(uint32_t address, unsigned reason);
int64_t race_native_ftol_invalid(void);

#if RACE_NATIVE_SHADOW
void race_native_shadow_read(uint32_t address, void *out, size_t bytes);
void race_native_shadow_write(uint32_t address, const void *in, size_t bytes);
#define nx_read race_native_shadow_read
#define nx_write race_native_shadow_write
#elif RACE_NATIVE_WORKER
static inline __attribute__((always_inline)) void nx_read(uint32_t address, void *out, size_t bytes)
{
    const uintptr_t offset = race_native_worker_page[address >> 12];
    if (__builtin_expect(!(offset & 1) && (address & 4095u) <= 4096u - bytes, 1)) {
        __builtin_memcpy(out, (const void *)((uintptr_t)address + (offset & ~(uintptr_t)2)), bytes);
        return;
    }
    race_native_worker_read_slow(address, out, bytes);
}

static inline __attribute__((always_inline)) void nx_write(uint32_t address, const void *in, size_t bytes)
{
    const uintptr_t offset = race_native_worker_page[address >> 12];
    if (__builtin_expect(!(offset & 3) && (address & 4095u) <= 4096u - bytes, 1)) {
        __builtin_memcpy((void *)((uintptr_t)address + offset), in, bytes);
        return;
    }
    race_native_worker_write_slow(address, in, bytes);
}
#else
static inline __attribute__((always_inline)) void nx_read(uint32_t address, void *out, size_t bytes)
{
    const uintptr_t offset = race_native_page[address >> 12];
    if (__builtin_expect(!(offset & 1) && (address & 4095u) <= 4096u - bytes, 1)) {
        __builtin_memcpy(out, (const void *)((uintptr_t)address + offset), bytes);
        return;
    }
    race_native_read_slow(address, out, bytes);
}

static inline __attribute__((always_inline)) void nx_write(uint32_t address, const void *in, size_t bytes)
{
    const uintptr_t offset = race_native_write_page[address >> 12];
    if (__builtin_expect(!(offset & 1) && (address & 4095u) <= 4096u - bytes, 1)) {
        __builtin_memcpy((void *)((uintptr_t)address + offset), in, bytes);
        return;
    }
    race_native_write_slow(address, in, bytes);
}
#endif

#define g_image_delta 0u
// 11.35: the guest access helpers of native_cpu.h (rd32, wr32, rdf32 …) always inline; 0 = as until 11.34 (GCC decides).
#ifndef NATIVE_HELPERS_ALWAYS_INLINE
#define NATIVE_HELPERS_ALWAYS_INLINE 1
#endif
#if NATIVE_HELPERS_ALWAYS_INLINE
#define NX_HELPER_INLINE __attribute__((always_inline))
#else
#define NX_HELPER_INLINE
#endif
#include "native_cpu.h"

// The few RNG and HUD map operands that the view renderer keeps private
// (generate_race_tick.py VIEW_PRIVATE_OPERANDS) take the same route as
// race_tick_cpu.h view_rd*/view_wr*. A shadow run must not touch the view's
// state, so there an intercepted operand stops the shadow run.
#if RACE_NATIVE_SHADOW
void race_native_shadow_view_read(uint32_t address, void *out, size_t bytes);
void race_native_shadow_view_write(uint32_t address, const void *in, size_t bytes);
#define NX_VIEW_READ race_native_shadow_view_read
#define NX_VIEW_WRITE race_native_shadow_view_write
#elif RACE_NATIVE_WORKER
// CPU2's private copies of these operands lie on slow pages of its own table.
#define NX_VIEW_READ nx_read
#define NX_VIEW_WRITE nx_write
#else
void race_native_view_read(uint32_t address, void *out, size_t bytes);
void race_native_view_write(uint32_t address, const void *in, size_t bytes);
#define NX_VIEW_READ race_native_view_read
#define NX_VIEW_WRITE race_native_view_write
#endif
static inline uint8_t nx_view_rd8(uint32_t a) { uint8_t v; NX_VIEW_READ(a, &v, sizeof(v)); return v; }
static inline uint16_t nx_view_rd16(uint32_t a) { uint16_t v; NX_VIEW_READ(a, &v, sizeof(v)); return v; }
static inline uint32_t nx_view_rd32(uint32_t a) { uint32_t v; NX_VIEW_READ(a, &v, sizeof(v)); return v; }
static inline void nx_view_wr8(uint32_t a, uint8_t v) { NX_VIEW_WRITE(a, &v, sizeof(v)); }
static inline void nx_view_wr32(uint32_t a, uint32_t v) { NX_VIEW_WRITE(a, &v, sizeof(v)); }

// 11.45: rep movs and rep stos, page by page instead of element by element (generator: REP_TEXT). The direction flag is always clear here:
// no translation contains std, and none starts while it is set. As before, an element on a slow page or across a page border takes the
// slow path alone, and the pages are looked up again after it: it may have made them fast (frame_image.c notes the first write to a
// page, CPU2 gets its own copy). A target less than its size above the source repeats a pattern: element by element, never memcpy.
#if RACE_NATIVE_SHADOW
#define NX_READ_OFFSET(a) ((void)(a), (uintptr_t)1)  // the shadow run notes every access
#define NX_WRITE_OFFSET(a) ((void)(a), (uintptr_t)1)
#elif RACE_NATIVE_WORKER
static inline uintptr_t nx_read_offset(uint32_t a) { return race_native_worker_page[a >> 12] & ~(uintptr_t)2; }
static inline uintptr_t nx_write_offset(uint32_t a)
{
    const uintptr_t offset = race_native_worker_page[a >> 12];
    return offset & 2 ? 1 : offset;
}
#define NX_READ_OFFSET(a) nx_read_offset(a)
#define NX_WRITE_OFFSET(a) nx_write_offset(a)
#else
#define NX_READ_OFFSET(a) race_native_page[(a) >> 12]
#define NX_WRITE_OFFSET(a) race_native_write_page[(a) >> 12]
#endif
#define NX_REP_FUNC static __attribute__((noinline, unused))
enum { NX_REP_CALL_BYTES = 32 };  // below it a call of memcpy or memset costs more than the loop

static inline __attribute__((always_inline)) uint32_t nx_page_left(uint32_t a) { return 4096u - (a & 4095u); }

static inline __attribute__((always_inline)) void nx_rep_copy(uint32_t to, uint32_t from, uint32_t count, const uint32_t size)
{
    while (count) {
        const uintptr_t in = NX_READ_OFFSET(from), out = NX_WRITE_OFFSET(to);
        uint32_t n = 0;
        if (__builtin_expect(!((in | out) & 1), 1)) {
            const uint32_t left = nx_page_left(from) < nx_page_left(to) ? nx_page_left(from) : nx_page_left(to);
            n = left / size < count ? left / size : count;
        }
        if (!n) {
            uint32_t value = 0;
            nx_read(from, &value, size);
            nx_write(to, &value, size);
            n = 1;
        } else {
            const uint8_t *source = (const uint8_t *)((uintptr_t)from + in);
            uint8_t *target = (uint8_t *)((uintptr_t)to + out);
            const uint32_t bytes = n * size;
            if (bytes >= NX_REP_CALL_BYTES && (uintptr_t)target - (uintptr_t)source >= bytes
                && (uintptr_t)source - (uintptr_t)target >= bytes) memcpy(target, source, bytes);
            else for (uint32_t i = 0; i < bytes; i += size) {
                uint32_t value;
                __builtin_memcpy(&value, source + i, size);
                __builtin_memcpy(target + i, &value, size);
            }
        }
        to += n * size;
        from += n * size;
        count -= n;
    }
}

static inline __attribute__((always_inline)) void nx_rep_fill(uint32_t to, uint32_t value, uint32_t count, const uint32_t size)
{
    const uint8_t low = (uint8_t)value;
    const bool plain = size == 1 || (size == 2 ? (value & 0xffff) == low * 0x101u : value == low * 0x01010101u);
    while (count) {
        const uintptr_t out = NX_WRITE_OFFSET(to);
        uint32_t n = 0;
        if (__builtin_expect(!(out & 1), 1)) n = nx_page_left(to) / size < count ? nx_page_left(to) / size : count;
        if (!n) {
            nx_write(to, &value, size);
            n = 1;
        } else {
            uint8_t *target = (uint8_t *)((uintptr_t)to + out);
            const uint32_t bytes = n * size;
            if (plain && bytes >= NX_REP_CALL_BYTES) memset(target, low, bytes);
            else for (uint32_t i = 0; i < bytes; i += size) __builtin_memcpy(target + i, &value, size);
        }
        to += n * size;
        count -= n;
    }
}

NX_REP_FUNC void nx_rep_movs1(uint32_t to, uint32_t from, uint32_t count) { nx_rep_copy(to, from, count, 1); }
NX_REP_FUNC void nx_rep_movs2(uint32_t to, uint32_t from, uint32_t count) { nx_rep_copy(to, from, count, 2); }
NX_REP_FUNC void nx_rep_movs4(uint32_t to, uint32_t from, uint32_t count) { nx_rep_copy(to, from, count, 4); }
NX_REP_FUNC void nx_rep_stos1(uint32_t to, uint32_t value, uint32_t count) { nx_rep_fill(to, value, count, 1); }
NX_REP_FUNC void nx_rep_stos2(uint32_t to, uint32_t value, uint32_t count) { nx_rep_fill(to, value, count, 2); }
NX_REP_FUNC void nx_rep_stos4(uint32_t to, uint32_t value, uint32_t count) { nx_rep_fill(to, value, count, 4); }
// The registers go in as values: a pointer to c would keep all registers of the function in memory.
#define NX_REP_MOVS(size) do { \
    if (c->ecx) { \
        nx_rep_movs##size(c->edi, c->esi, c->ecx); \
        c->esi += c->ecx * size##u; c->edi += c->ecx * size##u; c->ecx = 0; \
    } \
} while (0)
#define NX_REP_STOS(size) do { \
    if (c->ecx) { \
        nx_rep_stos##size(c->edi, c->eax, c->ecx); \
        c->edi += c->ecx * size##u; c->ecx = 0; \
    } \
} while (0)

typedef struct {
    uint32_t address;
    void (*run)(CPU *);
    unsigned flags;  // race_native.h RACE_NATIVE_ENTRY_SITE, RACE_NATIVE_MAY_YIELD
} RaceNativeEntry;

#if RACE_NATIVE_SHADOW
#define NX_NAME(a) race_native_shadow_##a
#define NX_TABLE race_native_shadow_table
#define NX_TABLE_COUNT race_native_shadow_count
#elif RACE_NATIVE_WORKER
#define NX_NAME(a) race_native_worker_##a
#define NX_TABLE race_native_worker_table
#define NX_TABLE_COUNT race_native_worker_count
#else
#define NX_NAME(a) race_native_##a
#define NX_TABLE race_native_table
#define NX_TABLE_COUNT race_native_count
#endif
#define NX_FUNC(a) void NX_NAME(a)(CPU *const g)

// Diagnostic builds (worker_samples.h): the translation CPU2 runs right now, for its sampler.
#include "worker_samples.h"
#if RACE_WORKER_SAMPLES && !RACE_NATIVE_SHADOW
#if RACE_NATIVE_WORKER
#define NX_PLACE race_worker_where
#else
#define NX_PLACE race_game_where
#endif
static inline void nx_where_restore(const uint32_t *before) { NX_PLACE = *before; }
#define NX_WHERE(a) const uint32_t nx_where_before __attribute__((cleanup(nx_where_restore))) = NX_PLACE; \
    NX_PLACE = (a)
#else
#define NX_WHERE(a) do { } while (0)
#endif

// A shadow run must end even if a translation loops: loop headers and calls
// draw from a budget, and running out stops the shadow run (fault 8 or 9).
#if RACE_NATIVE_SHADOW
extern uint32_t race_native_loop_budget, race_native_call_depth;
#define NX_LOOP(a) do { if (__builtin_expect(--race_native_loop_budget == 0, 0)) race_native_fault((a), 8); } while (0)
#define NX_DEPTH_ENTER() do { if (__builtin_expect(++race_native_call_depth > 2048, 0)) race_native_fault(0, 9); } while (0)
#define NX_DEPTH_EXIT() (--race_native_call_depth)
#else
#define NX_LOOP(a) do { } while (0)
#define NX_DEPTH_ENTER() do { } while (0)
#define NX_DEPTH_EXIT() ((void)0)
#endif

// 11.59 (port): a load converts all meshes in a pass that does not draw. The converted mesh starts with white vertex colours; the base
// colour of its material (all parts without a texture have one) only came with the first draw of its group by the game. Resident meshes
// replace that draw: a pod part the game never drew stayed white, on the picture the plain light of the scene (Teemto's engines, 28
// December). Now the pass applies the colours at once, with the game's own function (generate_native_functions.py GAME_CHANGES). The game
// computes the same again at every draw. Off with marker base-colors-late, and in the difftest, where nobody sets the variable.
#if RACE_NATIVE_SHADOW
static inline bool nx_base_colors(uint32_t color_flags) { (void)color_flags; return false; }
#else
extern bool race_base_colors;
extern unsigned race_base_counts[2];  // meshes the pass converted, those with a base colour (race_native.h)
static inline bool nx_base_colors(uint32_t color_flags)
{
    if (!race_base_colors) return false;
    ++race_base_counts[0];
    race_base_counts[1] += color_flags != 0;
    return color_flags != 0;
}
#endif

// The x87 stack: values this function pushed are nx_s[0 .. nx_k-1] (st0 is
// the last), the rest is the caller's stack in g. nx_k changes by constants, so
// the compiler knows it at each instruction and keeps the values in registers.
#define NX_ENTER() \
    CPU nx_cpu; \
    CPU *const c = &nx_cpu; \
    c->eax = g->eax; c->ecx = g->ecx; c->edx = g->edx; c->ebx = g->ebx; \
    c->esp = g->esp; c->ebp = g->ebp; c->esi = g->esi; c->edi = g->edi; \
    c->cf = c->zf = c->sf = c->of = c->pf_operand = c->af = 0; \
    c->fpu_sw = g->fpu_sw; c->fs_base = g->fs_base; \
    c->cs = g->cs; c->ds = g->ds; c->es = g->es; c->fs = g->fs; c->gs = g->gs; c->ss = g->ss; \
    double nx_s[8]; \
    int nx_k = 0; \
    int nx_top = g->fpu_top; \
    unsigned nx_valid = g->fpu_valid; \
    NX_DEPTH_ENTER()

#define NX_SYNC_OUT() do { \
    g->eax = c->eax; g->ecx = c->ecx; g->edx = c->edx; g->ebx = c->ebx; \
    g->esp = c->esp; g->ebp = c->ebp; g->esi = c->esi; g->edi = c->edi; \
    g->fpu_sw = c->fpu_sw; \
    for (int nx_j = 0; nx_j < nx_k; ++nx_j) { \
        nx_top = (nx_top - 1) & 7; \
        g->st[nx_top] = nx_s[nx_j]; \
        nx_valid |= 1u << nx_top; \
    } \
    nx_k = 0; \
    g->fpu_top = nx_top; \
    g->fpu_valid = (uint8_t)nx_valid; \
} while (0)

#define NX_SYNC_IN() do { \
    c->eax = g->eax; c->ecx = g->ecx; c->edx = g->edx; c->ebx = g->ebx; \
    c->esp = g->esp; c->ebp = g->ebp; c->esi = g->esi; c->edi = g->edi; \
    c->fpu_sw = g->fpu_sw; \
    nx_top = g->fpu_top; \
    nx_valid = g->fpu_valid; \
} while (0)

#define NX_CALL(a) do { NX_SYNC_OUT(); NX_NAME(a)(g); NX_SYNC_IN(); } while (0)
// Calls to functions the old dispatcher runs as hand-written C (BRIDGED in the
// generator): the bridge runs that C on the synced state or declines.
#if RACE_NATIVE_SHADOW || RACE_NATIVE_WORKER
#define NX_BRIDGE_CALL(a) NX_CALL(a)
#else
bool race_native_bridge(void *cpu, uint32_t target);
#define NX_BRIDGE_CALL(a) do { \
    NX_SYNC_OUT(); \
    if (!race_native_bridge(g, 0x##a##u)) NX_NAME(a)(g); \
    NX_SYNC_IN(); \
} while (0)
#endif
#define NX_EXIT() do { NX_SYNC_OUT(); NX_DEPTH_EXIT(); } while (0)

// Hand-over to the old dispatcher (race_native.c). The translation runs in a
// fiber: race_native_yield switches to the dispatcher, which runs the old path
// from eip and resumes the fiber once it reaches await_eip with esp above
// await_esp. NX_OLD_CALL: the old path runs the callee (return address already
// pushed), the translation continues after the call. NX_LEAVE: the old path
// runs the rest of this function, the translation continues in its caller.
// A shadow run stops there (reasons 20 and 21).
void race_native_yield(CPU *g, uint32_t eip, uint32_t await_eip, uint32_t await_esp, unsigned kind);
#define NX_FLAGS_OUT() do { \
    g->cf = c->cf; g->zf = c->zf; g->sf = c->sf; g->of = c->of; g->pf_operand = c->pf_operand; g->af = c->af; \
} while (0)
#if RACE_NATIVE_SHADOW
#define NX_LEAVE_SETUP() do { } while (0)
#define NX_OLD_CALL(t, r) race_native_fault((t), 20)
#define NX_LEAVE(t) race_native_fault((t), 21)
#else
#define NX_LEAVE_SETUP() const uint32_t nx_entry_esp = g->esp; const uint32_t nx_return = rd32(nx_entry_esp)
#define NX_OLD_CALL(t, r) do { \
    const uint32_t nx_t = (t); \
    NX_SYNC_OUT(); NX_FLAGS_OUT(); \
    race_native_yield(g, nx_t, (r), g->esp, 1); \
    NX_SYNC_IN(); \
} while (0)
#define NX_LEAVE(t) do { \
    const uint32_t nx_t = (t); \
    NX_SYNC_OUT(); NX_FLAGS_OUT(); \
    race_native_yield(g, nx_t, nx_return, nx_entry_esp, 2); \
    NX_SYNC_IN(); \
    goto nx_exit; \
} while (0)
#endif

// CPU2 runs through the addresses the dispatcher knows (generate_native_functions.py WORKER_PLAIN, WORKER_SITES, WORKER_ENTRIES),
// as long as no marker needs them. NX_SITE_HOOK: the C of that address, then on here or at one of the named labels.
// 10.27: the game thread does the same while it draws a menu (race_tick.c menu_direct_blocked).
#if !RACE_NATIVE_SHADOW
#if RACE_NATIVE_WORKER
extern bool race_worker_direct;
#define NX_THROUGH __builtin_expect(race_worker_direct, 1)
#define NX_STOPS __builtin_expect(!race_worker_direct, 0)
#else
extern bool race_game_direct;
#define NX_THROUGH race_game_direct
#define NX_STOPS !race_game_direct
#endif
uint32_t race_worker_site(void *cpu, uint32_t address);
unsigned race_worker_enter(void *cpu, uint32_t address);  // 0: run the function, 1: done, 2: run it, then race_worker_leave
void race_worker_leave(void *cpu, uint32_t address);
#define NX_FLAGS_IN() do { \
    c->cf = g->cf; c->zf = g->zf; c->sf = g->sf; c->of = g->of; c->pf_operand = g->pf_operand; c->af = g->af; \
} while (0)
#define NX_GO(label) if (nx_to == 0x##label##u) goto L_##label;
#define NX_SITE_PLAIN(a) do { if (NX_STOPS) NX_LEAVE(a); } while (0)
#define NX_SITE_HOOK(a, go) do { \
    if (NX_STOPS) NX_LEAVE(a); \
    NX_SYNC_OUT(); NX_FLAGS_OUT(); \
    const uint32_t nx_to = race_worker_site(g, (a)); \
    NX_SYNC_IN(); \
    if (nx_to != (a)) { \
        NX_FLAGS_IN(); \
        go \
        NX_LEAVE(nx_to); \
    } \
} while (0)
#define NX_HOOK_CALL(a) do { \
    NX_SYNC_OUT(); \
    const unsigned nx_how = race_worker_enter(g, 0x##a##u); \
    if (nx_how != 1) { \
        NX_NAME(a)(g); \
        if (nx_how) race_worker_leave(g, 0x##a##u); \
    } \
    NX_SYNC_IN(); \
} while (0)
#define NX_SITE_CALL(how, a) do { if (NX_THROUGH) how(a); else NX_LEAVE(0x##a##u); } while (0)
// 10.70: an indirect call whose return address only CPU2 runs through (std3D_DrawRenderList, DrawIndexedPrimitive).
#define NX_SITE_ICALL(t, r) do { const uint32_t nx_st = (t); if (NX_STOPS) NX_LEAVE(nx_st); NX_ICALL(nx_st, (r)); } while (0)
#define NX_DIRECT_CALL(how, a, r) do { if (NX_THROUGH) how(a); else NX_OLD_CALL(0x##a##u, (r)); } while (0)
#else
#define NX_SITE_PLAIN(a) NX_LEAVE(a)
#define NX_SITE_HOOK(a, go) NX_LEAVE(a)
#define NX_SITE_CALL(how, a) NX_LEAVE(0x##a##u)
#define NX_SITE_ICALL(t, r) NX_LEAVE(t)
#define NX_DIRECT_CALL(how, a, r) NX_OLD_CALL(0x##a##u, (r))
#endif

// Indirect call (return address pushed). A target the old path would run as
// a translation at its entry (race_native_is_entry: no special entry, no
// bridge) runs directly as with NX_CALL; any other target is handed over.
#if RACE_NATIVE_SHADOW
#define NX_ICALL(t, r) NX_OLD_CALL(t, r)
#else
void (*race_native_indirect(uint32_t target))(CPU *);
#if RACE_NATIVE_WORKER
// 11.46: about 150 of the 160 hand-overs of a picture were Direct3D calls: two fiber switches and a turn of the dispatcher each. The same
// C function runs from here, on the fiber (race_tick.c). False: not one of its methods or it refused, the dispatcher takes the call.
bool race_worker_host_call(void *cpu, uint32_t target);
enum { NX_HOST_CODE = 0x50002000 };
#define NX_ICALL(t, r) do { \
    const uint32_t nx_it = (t); \
    bool nx_done = false; \
    if (nx_it >= NX_HOST_CODE) { NX_SYNC_OUT(); nx_done = race_worker_host_call(g, nx_it); NX_SYNC_IN(); } \
    if (!nx_done) { \
        void (*const nx_run)(CPU *) = race_native_indirect(nx_it); \
        if (nx_run) { NX_SYNC_OUT(); nx_run(g); NX_SYNC_IN(); } \
        else NX_OLD_CALL(nx_it, (r)); \
    } \
} while (0)
#else
#define NX_ICALL(t, r) do { \
    const uint32_t nx_it = (t); \
    void (*const nx_run)(CPU *) = race_native_indirect(nx_it); \
    if (nx_run) { NX_SYNC_OUT(); nx_run(g); NX_SYNC_IN(); } \
    else NX_OLD_CALL(nx_it, (r)); \
} while (0)
#endif
#endif

static inline double nx_ring_pop(CPU *g, int *top, unsigned *valid)
{
    const double value = g->st[*top];
    *valid &= ~(1u << *top);
    *top = (*top + 1) & 7;
    return value;
}

#define fpush(c_, v) do { \
    const double nx_v = (v); \
    if (__builtin_expect(nx_k == 8, 0)) race_native_fault(0, 1); \
    else nx_s[nx_k++] = nx_v; \
} while (0)
#define fpop(c_) (nx_k > 0 ? nx_s[--nx_k] : nx_ring_pop(g, &nx_top, &nx_valid))
#define fst(c_, i) ((nx_k - 1 - (i)) >= 0 ? &nx_s[nx_k - 1 - (i)] : &g->st[(nx_top + (i) - nx_k) & 7])

// race_tick_status: sticky exception bits, condition codes and TOP.
#define nx_status(c_) ((uint16_t)(race_native_x87_sticky | ((c_)->fpu_sw & 0x4700u) \
    | ((unsigned)((nx_top - nx_k) & 7) << 11)))

// race_tick.c run_ftol: the CRT's scratch writes, flags, result and x87 pop.
#define NX_FTOL() do { \
    const double nx_value = *fst(c, 0); \
    const bool nx_live = nx_k > 0 || ((nx_valid >> nx_top) & 1u); \
    const int64_t nx_result = nx_live && nx_value >= -0x1p63 && nx_value < 0x1p63 \
        ? (int64_t)nx_value : race_native_ftol_invalid(); \
    const uint16_t nx_chop = race_native_x87_control | 0x0c00u; \
    const uint64_t nx_bits = (uint64_t)nx_result; \
    wr32(c->esp - 4, c->ebp); \
    wr16(c->esp - 6, race_native_x87_control); \
    wr16(c->esp - 8, nx_chop); \
    nx_write(c->esp - 16, &nx_bits, sizeof(nx_bits)); \
    flags_logicz(c, nx_chop >> 8, 1); \
    c->eax = (uint32_t)nx_bits; \
    c->edx = (uint32_t)(nx_bits >> 32); \
    (void)fpop(c); \
    c->esp += 4; \
} while (0)

// race_tick_cpu.h race_tick_integer_divide, with a fault instead of a fallback.
static inline bool nx_integer_divide(CPU *c, uint32_t divisor, unsigned bits, bool signed_division)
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
        if (denominator == 0 || (dividend == INT64_MIN && denominator == -1)) return false;
        const int64_t value = dividend / denominator;
        const int64_t limit = radix / 2;
        if (value < -limit || value >= limit) return false;
        quotient = (uint32_t)value;
        remainder = (uint32_t)(dividend - value * denominator);
    } else {
        if ((numerator >> bits) >= divisor) return false;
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

#define NX_DIVIDE(divisor, bits, signed_division, address) do { \
    if (!nx_integer_divide(c, (divisor), (bits), (signed_division))) race_native_fault((address), 2); \
} while (0)

// Layout check against race_tick_cpu.h, done by the integration at start.
extern const uint32_t race_native_layout[9];
extern const uint32_t race_native_bridged[];
extern const unsigned race_native_bridged_count;
