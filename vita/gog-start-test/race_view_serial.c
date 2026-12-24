#include "race_view_serial.h"
#include "frame_image.h"

#include "gog_start.h"
#include "race_drive.h"
#include "race_tick.h"
#include "render_thread.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <unicorn/x86.h>

enum {
    VIEW_ENTRY = 0x00445a10, VIEW_CALL = 0x00445a1a, VIEW_RETURN = 0x00445a1f,
    MAIN_VIEW_RETURN = 0x00423703, DISPLAY_UPDATE = 0x00489ab0, NEXT_TICK = 0x00445991,
    RACE_TEARDOWN = 0x0045dd80, CAMERA = 0x00df7f2c, TRACK_ROOT = 0x00e287ec,
    DISPLAY_FLIP_RETURN = 0x00489aee, MAX_SAMPLES = 512,
    RNG = 0x004816b0, RNG_END = 0x004816ed, RNG_STATE = 0x0050cb7c, RNG_READY = 0x0050cb80,
    PAUSE_STATE = 0x0050c5f0,
    HUD_MAP_DRAW = 0x0044ff30, HUD_MAP_END = 0x004500f8, HUD_TEXT_DRAW = 0x00450280,
    HUD_MAP_COUNT = 0x0050c764, HUD_MAP_XY = 0x00e2c080, HUD_MAP_TYPE = 0x00e345a0, HUD_MAP_LIMIT = 190,
    MAX_DEPENDENCIES = 1024,
    VIEW_MEMORY_PAGE_SHIFT = 12, VIEW_MEMORY_PAGE_SLOTS = 4096,
    VIEW_READ = 1, VIEW_WRITE = 2, SCENE_READ = 4, SCENE_WRITE = 8, TICK_READ = 16, TICK_WRITE = 32,
};

typedef struct {
    unsigned frame, load, render_frame;
    uint32_t entry, entry_stack, camera, track_root;
    uint64_t captured, capture_us;
    bool replay, pods_ready;
} ViewWork;

typedef struct {
    uint64_t first;
    uint32_t pc, resume;
    unsigned native, count;
} ViewBridge;

typedef struct {
    ViewWork input;
    uint32_t resume;
    uint64_t began, ended, joined;
    uint64_t logical_flip, tick_begin, tick_end;
    unsigned next_tick;
    ViewBridge bridges[5];
    unsigned direct_devices;
    int cpu;
    bool complete;
} ViewSample;

typedef struct {
    uint64_t time;
    unsigned frame;
    uint32_t caller, seed, dots;
    char phase;
    bool arm;
} ViewDependency;

typedef struct {
    uint32_t seed;
    uint8_t initialized;
    bool local, dirty;
} ViewRandom;

typedef struct {
    uint32_t count;
    int16_t positions[HUD_MAP_LIMIT][2];
    uint8_t types[HUD_MAP_LIMIT];
    bool local, dirty;
} ViewMap;

typedef struct {
    uint32_t page_tag;
    uint8_t access;
} ViewMemoryPage;

typedef struct {
    unsigned frame, load, next_tick, dropped;
    unsigned host_accesses, native_accesses;
    bool worker_complete, tick_complete;
    ViewMemoryPage pages[VIEW_MEMORY_PAGE_SLOTS];
} ViewMemorySample;

typedef struct {
    uint32_t seed_before, seed_after, dots_before;
    bool published;
} ViewGameOutputs;

typedef enum {
    VIEW_GUEST_EXECUTE, VIEW_GUEST_INVALIDATE, VIEW_GUEST_FLUSH,
} ViewGuestOperation;

typedef struct {
    uint64_t start, end;
    size_t instructions;
    ViewGuestOperation operation;
    uc_err result;
    RaceRegion stopped_region;
    bool pending;
} ViewGuestRequest;

static ViewMemorySample memory_samples[] = {{.frame = 13}, {.frame = 67}};
static ViewMemorySample *memory_sample;
static unsigned memory_read_bit;
static atomic_uintptr_t memory_owner;
bool race_view_memory_enabled;

static struct {
    uc_engine *guest;
    uc_context *registers;
    FILE *report;
    RaceViewExecute execute;
    void *owner;
    SceUID worker, ready, done, guest_done, game_thread;
    ViewWork input;
    WorldViewPods pods;
    unsigned captured_pod_snapshots, used_pod_snapshots;
    ViewSample result, samples[MAX_SAMPLES];
    unsigned recorded, views, bypassed, interrupted;
    ViewDependency dependencies[MAX_DEPENDENCIES];
    unsigned dependencies_count, dependencies_dropped;
    bool trace, tick, private_state, bridge_error, private_execution, direct_devices, private_stack;
    bool early_game_outputs, split_game_tail;
    unsigned split_admitted, split_original;
    ViewGameOutputs game_outputs;
    unsigned outputs_published, outputs_verified, outputs_restored;
    bool keep_guest_owner, fast_owner, request_fast_owner;
    uintptr_t game_owner_key;
    ViewGuestRequest guest_request;
    unsigned guest_requests, guest_region_stops, guest_cache_requests, guest_unexpected_thread;
    uint64_t guest_execution_us;
    ViewBridge bridges[5];
    unsigned scene_part, direct_count;
    unsigned device_counts[WIN32_DRAW_INTERFACE_COUNT][WIN32_DRAW_METHOD_SLOTS];
    ViewRandom random;
    ViewMap map;
    unsigned random_advances, random_commits, map_reads, map_commits, random_fallbacks, map_fallbacks;
    uint32_t flip_thunk;
    bool opened, enabled, pending, active, stopping;
} view = {.worker = -1, .ready = -1, .done = -1, .guest_done = -1, .game_thread = -1};

static ViewMemorySample *find_memory_sample(unsigned frame)
{
    for (unsigned i = 0; i < sizeof(memory_samples) / sizeof(*memory_samples); ++i) {
        if (memory_samples[i].frame == frame) return &memory_samples[i];
    }
    return NULL;
}

bool race_view_fast_owner_enabled(void)
{
    return view.fast_owner;
}

static uintptr_t memory_thread_identity(void)
{
    return view.fast_owner ? race_view_tls_key() : (uintptr_t)sceKernelGetThreadId();
}

bool race_view_memory_sampling(void)
{
    const uintptr_t owner = atomic_load_explicit(&memory_owner, memory_order_acquire);
    return owner && owner == memory_thread_identity();
}

static void bind_memory_sample(ViewMemorySample *sample, unsigned read_bit)
{
    memory_sample = sample;
    memory_read_bit = read_bit;
    atomic_store_explicit(&memory_owner, sample ? memory_thread_identity() : 0, memory_order_release);
}

static void memory_note(uint32_t address, size_t bytes, bool write)
{
    if (!bytes || bytes - 1 > UINT32_MAX - address) return;
    const unsigned last = (address + bytes - 1) >> VIEW_MEMORY_PAGE_SHIFT;
    for (unsigned page = address >> VIEW_MEMORY_PAGE_SHIFT; page <= last; ++page) {
        const unsigned tag = page + 1;
        const unsigned hash = (page ^ (page >> 12)) % VIEW_MEMORY_PAGE_SLOTS;
        bool stored = false;
        for (unsigned probe = 0; probe < VIEW_MEMORY_PAGE_SLOTS; ++probe) {
            ViewMemoryPage *entry = &memory_sample->pages[(hash + probe) % VIEW_MEMORY_PAGE_SLOTS];
            if (entry->page_tag && entry->page_tag != tag) continue;
            entry->page_tag = tag;
            entry->access |= memory_read_bit << write;
            if (memory_read_bit == SCENE_READ) entry->access |= VIEW_READ << write;
            stored = true;
            break;
        }
        memory_sample->dropped += !stored;
    }
}

void race_view_memory_count(uint32_t address, size_t bytes, bool write)
{
    if (!race_view_memory_sampling()) return;
    ++memory_sample->native_accesses;
    memory_note(address, bytes, write);
}

// GNU ld redirects these symbols. Bind both names to the SDK's exact ABI
// so a change in Unicorn's public size type cannot silently truncate it.
__typeof__(uc_mem_read) __real_uc_mem_read, __wrap_uc_mem_read;
__typeof__(uc_mem_write) __real_uc_mem_write, __wrap_uc_mem_write;

uc_err __wrap_uc_mem_read(uc_engine *uc, uint64_t address, void *bytes, uint64_t size)
{
    const bool scene = race_tick_scene_scratch_live && race_tick_scene_scratch_guest(uc);
    if (size && size <= SIZE_MAX && (scene || uc == view.guest) && address <= UINT32_MAX) {
        const void *private = scene ? race_tick_scene_scratch_at((uint32_t)address, size) : NULL;
        if (!private) private = race_tick_view_stack_at((uint32_t)address, size);
        if (private) {
            memcpy(bytes, private, size);
            return UC_ERR_OK;
        }
    }
    if (scene && address <= UINT32_MAX && size <= SIZE_MAX && race_tick_scene_tail_producer()) {
        const void *mapped = race_tick_mapped_read((uint32_t)address, size);
        if (!mapped) return UC_ERR_READ_UNMAPPED;
        memcpy(bytes, mapped, size);
        return UC_ERR_OK;
    }
    const uc_err result = __real_uc_mem_read(uc, address, bytes, size);
    if (result == UC_ERR_OK && race_view_memory_enabled && race_view_memory_sampling() && size <= SIZE_MAX && uc == view.guest && address <= UINT32_MAX) {
        ++memory_sample->host_accesses;
        memory_note((uint32_t)address, size, false);
    }
    return result;
}

uc_err __wrap_uc_mem_write(uc_engine *uc, uint64_t address, const void *bytes, uint64_t size)
{
    const bool scene = race_tick_scene_scratch_live && race_tick_scene_scratch_guest(uc);
    if (size && size <= SIZE_MAX && (scene || uc == view.guest) && address <= UINT32_MAX) {
        void *private = scene ? race_tick_scene_scratch_at((uint32_t)address, size) : NULL;
        if (!private) private = race_tick_view_stack_at((uint32_t)address, size);
        if (private) {
            memcpy(private, bytes, size);
            return UC_ERR_OK;
        }
    }
    if (scene && address <= UINT32_MAX && size <= SIZE_MAX
        && !race_tick_scene_tail_check_store((uint32_t)address, size)) return UC_ERR_WRITE_UNMAPPED;
    if (frame_image_tracking && race_tick_is_guest(uc) && address <= UINT32_MAX && size <= SIZE_MAX)
        frame_image_note_tick((uint32_t)address, size);
    const uc_err result = __real_uc_mem_write(uc, address, bytes, size);
    if (result == UC_ERR_OK && race_view_memory_enabled && race_view_memory_sampling() && size <= SIZE_MAX && uc == view.guest && address <= UINT32_MAX) {
        ++memory_sample->host_accesses;
        memory_note((uint32_t)address, size, true);
    }
    return result;
}

static bool read_word(uc_engine *uc, uint32_t address, uint32_t *value)
{
    return uc_mem_read(uc, address, value, sizeof(*value)) == UC_ERR_OK;
}

static void capture_private_state(void)
{
    if (!view.private_state) return;
    uc_engine *guest = view.guest;
    view.bridge_error = false;
    view.random = (ViewRandom){0};
    ViewRandom *random = &view.random;
    random->local = read_word(guest, RNG_STATE, &random->seed)
        && uc_mem_read(guest, RNG_READY, &random->initialized, sizeof(random->initialized)) == UC_ERR_OK;
    ViewMap *map = &view.map;
    map->local = map->dirty = false;
    if (read_word(guest, HUD_MAP_COUNT, &map->count) && map->count <= HUD_MAP_LIMIT) {
        map->local = !map->count || (uc_mem_read(guest, HUD_MAP_XY, map->positions,
            map->count * sizeof(map->positions[0])) == UC_ERR_OK
            && uc_mem_read(guest, HUD_MAP_TYPE, map->types, map->count) == UC_ERR_OK);
    }
}

static void *private_operand(uint32_t address, size_t bytes)
{
    if (!view.active || !view.private_state) return NULL;
    if (view.random.local) {
        if (address == RNG_STATE && bytes == sizeof(view.random.seed)) return &view.random.seed;
        if (address == RNG_READY && bytes == sizeof(view.random.initialized)) return &view.random.initialized;
    }
    if (view.map.local && address == HUD_MAP_COUNT && bytes == sizeof(view.map.count)) return &view.map.count;
    return NULL;
}

bool race_view_serial_guest_read(uint32_t address, void *value, size_t bytes)
{
    const void *source = private_operand(address, bytes);
    if (!source && view.active && view.private_state && view.map.local) {
        const uint32_t offset = address - HUD_MAP_XY;
        const size_t size = view.map.count * sizeof(view.map.positions[0]);
        if (bytes <= size && offset <= size - bytes)
            source = (const uint8_t *)view.map.positions + offset;
        else if (bytes == 1 && address - HUD_MAP_TYPE < view.map.count)
            source = &view.map.types[address - HUD_MAP_TYPE];
        view.map_reads += source != NULL;
    }
    if (!source) return false;
    memcpy(value, source, bytes);
    return true;
}

bool race_view_serial_guest_write(uint32_t address, const void *value, size_t bytes)
{
    void *destination = private_operand(address, bytes);
    if (!destination) return false;
    memcpy(destination, value, bytes);
    if (address == HUD_MAP_COUNT) {
        view.map.dirty = true;
    } else {
        view.random.dirty = true;
        view.random_advances += address == RNG_STATE;
    }
    return true;
}

static bool write_game_outputs(uc_engine *guest, uint32_t seed, uint32_t dots)
{
    return uc_mem_write(guest, RNG_STATE, &seed, sizeof(seed)) == UC_ERR_OK
        && uc_mem_write(guest, HUD_MAP_COUNT, &dots, sizeof(dots)) == UC_ERR_OK;
}

static bool restore_game_outputs(uc_engine *guest)
{
    if (!view.game_outputs.published) return true;
    const bool restored = write_game_outputs(guest, view.game_outputs.seed_before, view.game_outputs.dots_before);
    view.game_outputs.published = false;
    view.early_game_outputs = false;
    ++view.outputs_restored;
    return restored;
}

static bool publish_game_outputs(uc_engine *guest)
{
    uint32_t pause;
    if (!view.early_game_outputs || !view.random.local || !view.random.initialized
        || !view.map.local || !view.map.count || !read_word(guest, PAUSE_STATE, &pause) || pause) return true;

    // The active map passes the positive-count gate in 0x450280. With the
    // normal running mode the draw advances this state twice and empties the
    // dots. Draw N itself must still read its own original seed and dots.
    const uint32_t first = view.random.seed * UINT32_C(0x41c64e6d) + UINT32_C(0x3039);
    const uint32_t second = first * UINT32_C(0x41c64e6d) + UINT32_C(0x3039);
    view.game_outputs = (ViewGameOutputs){
        .seed_before = view.random.seed, .seed_after = second, .dots_before = view.map.count, .published = true};
    if (!write_game_outputs(guest, second, 0)) return restore_game_outputs(guest);
    ++view.outputs_published;
    return true;
}

static bool validate_game_outputs(uc_engine *guest)
{
    if (!view.game_outputs.published) return true;
    if (!view.random.dirty || !view.map.dirty || view.random.seed != view.game_outputs.seed_after || view.map.count) {
        return restore_game_outputs(guest);
    }
    view.random.dirty = view.map.dirty = false;
    view.game_outputs.published = false;
    ++view.outputs_verified;
    return true;
}

static bool commit_random(uc_engine *guest)
{
    if (!view.random.dirty) return true;
    const bool saved = uc_mem_write(guest, RNG_STATE, &view.random.seed, sizeof(view.random.seed)) == UC_ERR_OK
        && uc_mem_write(guest, RNG_READY, &view.random.initialized, sizeof(view.random.initialized)) == UC_ERR_OK;
    view.random.dirty = false;
    view.random_commits += saved;
    return saved;
}

static bool commit_map(uc_engine *guest)
{
    if (!view.map.dirty) return true;
    const bool saved = uc_mem_write(guest, HUD_MAP_COUNT, &view.map.count, sizeof(view.map.count)) == UC_ERR_OK;
    view.map.dirty = false;
    view.map_commits += saved;
    return saved;
}

bool race_view_serial_original_bridge(uc_engine *guest, uint32_t pc)
{
    if (!view.active || !view.private_state) return true;
    if (view.random.local && pc >= RNG && pc < RNG_END) {
        if (!restore_game_outputs(guest) || !commit_random(guest)) return false;
        view.random.local = false;
        ++view.random_fallbacks;
    }
    if (view.map.local && ((pc >= HUD_MAP_DRAW && pc < HUD_MAP_END) || pc == HUD_TEXT_DRAW)) {
        if (!restore_game_outputs(guest) || !commit_map(guest)) return false;
        view.map.local = false;
        ++view.map_fallbacks;
    }
    return true;
}

static void original_private_operand(uc_engine *guest, uint64_t pc, uint32_t size, void *unused)
{
    (void)size;
    (void)unused;
    if (!race_view_serial_original_bridge(guest, (uint32_t)pc)) {
        view.bridge_error = true;
        uc_emu_stop(guest);
    }
}

static void enter_view(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!view.enabled || view.active || !render_thread_producer() || !race_tick_boonta_frame()) return;
    if (view.split_game_tail) {
        uint32_t stack, arguments[3];
        if (uc_reg_read(uc, UC_X86_REG_ESP, &stack) != UC_ERR_OK
            || uc_mem_read(uc, stack + 4, arguments, sizeof(arguments)) != UC_ERR_OK
            || arguments[0] != MAIN_VIEW_RETURN || (arguments[2] & 0xffffu) != 2u) {
            ++view.split_original;
            return;
        }
    }
    if (uc_emu_stop(uc) == UC_ERR_OK) view.pending = true;
}

static void leave_view(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (view.active) uc_emu_stop(uc);
}

bool race_view_serial_boundary(uint32_t pc)
{
    const bool body_return = view.split_game_tail && !view.input.replay && pc == VIEW_RETURN;
    return view.active && (pc == DISPLAY_UPDATE || body_return || pc == NEXT_TICK || pc == RACE_TEARDOWN
        || (view.flip_thunk && pc == view.flip_thunk));
}

bool race_view_serial_stop_flip(uc_engine *guest, uint32_t thunk, uint32_t caller)
{
    if (!view.active || caller != DISPLAY_FLIP_RETURN) return false;
    // The guest can reach the same Flip through already translated code.
    // Stop at the established COM callback before it mutates either state.
    if (uc_emu_stop(guest) != UC_ERR_OK) return false;
    view.flip_thunk = thunk;
    return true;
}

bool race_view_serial_active(void)
{
    return view.active;
}

const WorldViewPods *race_view_serial_pods(unsigned load)
{
    if (!view.active || !view.input.pods_ready || view.input.load != load) return NULL;
    return &view.pods;
}

void race_view_serial_pods_used(void)
{
    ++view.used_pod_snapshots;
}

static void measure_dependency(uc_engine *guest, char phase, uint32_t caller, bool arm)
{
    const unsigned frame = race_tick_boonta_frame();
    if (!view.trace || !((frame >= 9 && frame <= 13) || (frame >= 65 && frame <= 69))) return;
    if (view.dependencies_count == MAX_DEPENDENCIES) {
        ++view.dependencies_dropped;
        return;
    }
    ViewDependency *event = &view.dependencies[view.dependencies_count++];
    *event = (ViewDependency){.time = sceKernelGetSystemTimeWide(), .phase = phase,
        .caller = caller, .frame = frame, .arm = arm};
    read_word(guest, RNG_STATE, &event->seed);
    read_word(guest, HUD_MAP_COUNT, &event->dots);
}

void race_view_serial_trace_rng(uc_engine *guest, uint32_t stack, bool arm)
{
    if (!view.trace || (!view.active && !view.tick) || (view.active && view.input.replay)) return;
    uint32_t caller;
    if (read_word(guest, stack, &caller))
        measure_dependency(guest, view.active ? 'V' : 'T', caller, arm);
}

static void trace_original_rng(uc_engine *guest, uint64_t pc, uint32_t size, void *unused)
{
    (void)pc;
    (void)size;
    (void)unused;
    uint32_t stack;
    if (uc_reg_read(guest, UC_X86_REG_ESP, &stack) == UC_ERR_OK)
        race_view_serial_trace_rng(guest, stack, false);
}

void race_view_serial_logical_flip(unsigned rendered_frame)
{
    if (!view.split_game_tail || !view.recorded || view.active) return;
    ViewSample *sample = &view.samples[view.recorded - 1];
    if (sample->resume == VIEW_RETURN && sample->input.render_frame == rendered_frame && !sample->logical_flip)
        sample->logical_flip = sceKernelGetSystemTimeWide();
}

void race_view_serial_trace_tick(uc_engine *guest, bool enter)
{
    if (view.split_game_tail && view.recorded && !view.active) {
        ViewSample *sample = &view.samples[view.recorded - 1];
        const unsigned frame = race_tick_boonta_frame();
        if (sample->logical_flip && sample->input.frame + 1 == frame && sample->input.load == race_drive_load_count()) {
            if (enter && !sample->tick_begin) {
                sample->next_tick = frame;
                sample->tick_begin = sceKernelGetSystemTimeWide();
            } else if (!enter && sample->tick_begin && !sample->tick_end)
                sample->tick_end = sceKernelGetSystemTimeWide();
        }
    }
    if (race_view_memory_enabled && !view.active) {
        if (enter) {
            const unsigned frame = race_tick_boonta_frame();
            ViewMemorySample *sample = frame ? find_memory_sample(frame - 1) : NULL;
            if (sample && sample->worker_complete && !sample->next_tick && sample->load == race_drive_load_count()) {
                sample->next_tick = frame;
                bind_memory_sample(sample, TICK_READ);
            }
        } else if (race_view_memory_sampling()) {
            memory_sample->tick_complete = true;
            bind_memory_sample(NULL, 0);
        }
    }
    if (!view.trace) return;
    view.tick = enter;
    measure_dependency(guest, enter ? '<' : '>', 0, true);
}

void race_view_serial_note_bridge(RaceRegion region, uint32_t pc, uint32_t next, unsigned native)
{
    if (!view.active || !view.private_execution) return;
    unsigned slot;
    switch (region) {
    case RACE_REGION_HUD_OCCLUSION: slot = 0; break;
    case RACE_REGION_HUD: slot = view.scene_part + 1; break;
    case RACE_REGION_SCENE: slot = 2; break;
    case RACE_REGION_LIST: slot = 4; break;
    default: return;
    }
    ViewBridge *bridge = &view.bridges[slot];
    if (!bridge->count++) {
        bridge->first = sceKernelGetSystemTimeWide();
        bridge->pc = pc;
        bridge->resume = next;
        bridge->native = native;
    }
}

void race_view_serial_note_scene(bool entering)
{
    if (view.active && view.private_execution) view.scene_part = entering ? 1 : 2;
    if (race_view_memory_enabled && race_view_memory_sampling())
        memory_read_bit = entering ? SCENE_READ : VIEW_READ;
}

bool race_view_serial_direct_devices(void)
{
    return view.active && view.private_execution && view.direct_devices;
}

bool race_view_serial_private_stack(void)
{
    return view.active && view.private_execution && view.private_stack;
}

void race_view_serial_note_device(unsigned interface, unsigned method)
{
    ++view.direct_count;
    ++view.device_counts[interface][method];
}

static bool delegate_guest(uc_engine *guest)
{
    return view.keep_guest_owner && guest == view.guest && sceKernelGetThreadId() == view.worker;
}

static uc_err request_guest(ViewGuestRequest request)
{
    // Keep JIT cache writes, translation, and the original guest callbacks
    // on the game thread.
    request.pending = true;
    view.guest_request = request;
    if (sceKernelSignalSema(view.done, 1) < 0 || sceKernelWaitSema(view.guest_done, 1, NULL) < 0)
        return UC_ERR_RESOURCE;
    // The guest hook ran on CPU1. Hand its stop back to the dispatcher
    // running this region's continuation on CPU2.
    race_tick_bind_view_execution(true);
    if (request.operation == VIEW_GUEST_EXECUTE) race_tick_set_pending(view.guest_request.stopped_region);
    return view.guest_request.result;
}

uc_err race_view_guest_execute(uc_engine *guest, uint32_t start, uint32_t end, size_t limit)
{
    if (race_tick_scene_scratch_live && !race_tick_scene_tail_running() && !race_tick_scene_scratch_game_tail(start))
        race_tick_scene_scratch_bridge(start);
    return delegate_guest(guest) ? request_guest((ViewGuestRequest){
        .start = start, .end = end, .instructions = limit, .operation = VIEW_GUEST_EXECUTE})
        : uc_emu_start(guest, start, end, 0, limit);
}

uc_err race_view_guest_invalidate(uc_engine *guest, uint64_t start, uint64_t end)
{
    if (race_tick_scene_scratch_live && !race_tick_scene_tail_running() && !race_tick_scene_scratch_game_tail(start))
        race_tick_scene_scratch_bridge(start);
    return delegate_guest(guest) ? request_guest((ViewGuestRequest){
        .start = start, .end = end, .operation = VIEW_GUEST_INVALIDATE})
        : uc_ctl_remove_cache(guest, start, end);
}

uc_err race_view_guest_flush(uc_engine *guest)
{
    return delegate_guest(guest) ? request_guest((ViewGuestRequest){.operation = VIEW_GUEST_FLUSH})
        : uc_ctl_flush_tb(guest);
}

static bool wait_for_view(void)
{
    while (sceKernelWaitSema(view.done, 1, NULL) >= 0) {
        ViewGuestRequest *request = &view.guest_request;
        if (!view.keep_guest_owner || !request->pending) return true;
        const SceUID thread = sceKernelGetThreadId();
        if (thread != view.game_thread) ++view.guest_unexpected_thread;
        render_thread_serial_producer(thread);
        race_tick_bind_view_execution(true);
        const uint64_t started = sceKernelGetSystemTimeWide();
        switch (request->operation) {
        case VIEW_GUEST_EXECUTE:
            request->result = uc_emu_start(view.guest, request->start, request->end, 0, request->instructions);
            request->stopped_region = race_tick_pending();
            view.guest_region_stops += request->stopped_region != RACE_REGION_NONE;
            ++view.guest_requests;
            break;
        case VIEW_GUEST_INVALIDATE:
            request->result = uc_ctl_remove_cache(view.guest, request->start, request->end);
            ++view.guest_cache_requests;
            break;
        case VIEW_GUEST_FLUSH:
            request->result = uc_ctl_flush_tb(view.guest);
            ++view.guest_cache_requests;
            break;
        }
        view.guest_execution_us += sceKernelGetSystemTimeWide() - started;
        race_tick_bind_view_execution(false);
        render_thread_serial_producer(view.worker);
        request->pending = false;
        if (sceKernelSignalSema(view.guest_done, 1) < 0) return false;
    }
    return false;
}

static int serial_worker(SceSize size, void *unused)
{
    (void)size;
    (void)unused;
    if (view.request_fast_owner) {
        const uintptr_t key = race_view_tls_key();
        view.fast_owner = key && view.game_owner_key && key != view.game_owner_key;
        sceKernelSignalSema(view.done, 1);
    }
    while (sceKernelWaitSema(view.ready, 1, NULL) >= 0) {
        if (view.stopping) return 0;
        const ViewWork input = view.input;
        ViewSample sample = {.input = input, .cpu = -1};
        SceKernelThreadInfo info = {.size = sizeof(info)};
        if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) == 0) sample.cpu = info.currentCpuId;
        sample.began = sceKernelGetSystemTimeWide();
        // Keep one live guest owner. Transfers and mutating original callbacks
        // run once on this thread while the game stays parked at VIEW_ENTRY.
        if (uc_context_restore(view.guest, view.registers) == UC_ERR_OK) {
            view.flip_thunk = 0;
            view.active = true;
            if (view.private_execution) {
                memset(view.bridges, 0, sizeof(view.bridges));
                view.scene_part = view.direct_count = 0;
                race_tick_bind_view_execution(true);
            }
            render_thread_serial_producer(sceKernelGetThreadId());
            if (race_view_memory_enabled && !input.replay) {
                ViewMemorySample *sample = find_memory_sample(input.frame);
                if (sample && !sample->load) {
                    sample->load = input.load;
                    bind_memory_sample(sample, VIEW_READ);
                }
            }
            const bool split = view.split_game_tail && !input.replay;
            const uint32_t stop = split ? VIEW_RETURN : DISPLAY_UPDATE;
            sample.complete = view.execute(view.guest, view.owner, input.entry, stop, &sample.resume);
            if (sample.complete && split) {
                uint32_t sp;
                sample.complete = sample.resume == VIEW_RETURN
                    && uc_reg_read(view.guest, UC_X86_REG_ESP, &sp) == UC_ERR_OK && sp == input.entry_stack;
            }
            if (race_view_memory_enabled && race_view_memory_sampling()) {
                memory_sample->worker_complete = sample.complete;
                bind_memory_sample(NULL, 0);
            }
            if (view.private_execution) {
                memcpy(sample.bridges, view.bridges, sizeof(sample.bridges));
                sample.direct_devices = view.direct_count;
                race_tick_bind_view_execution(false);
            }
            sample.complete = sample.complete && !view.bridge_error;
            if (!input.replay && view.private_state) measure_dependency(view.guest, 'W', sample.resume, false);
            render_thread_serial_producer(-1);
            view.active = false;
        }
        sample.ended = sceKernelGetSystemTimeWide();
        view.result = sample;
        sceKernelSignalSema(view.done, 1);
    }
    return -1;
}

bool race_view_serial_open(uc_engine *guest, FILE *log, RaceViewExecute execute, void *owner)
{
    if (!gog_isolated_saves || sceIoRemove("ux0:/data/SW_RACER/race-view-serial.txt") < 0) return true;
    if (!render_thread_producer()) return true;

    view.guest = guest;
    view.report = log;
    view.game_thread = sceKernelGetThreadId();
    view.execute = execute;
    view.owner = owner;
    view.opened = true;
    view.ready = sceKernelCreateSema("RacerViewReady", 0, 0, 1, NULL);
    view.done = sceKernelCreateSema("RacerViewDone", 0, 0, 1, NULL);
    if (view.ready < 0 || view.done < 0 || uc_context_alloc(guest, &view.registers) != UC_ERR_OK) return false;

    view.split_game_tail = sceIoRemove("ux0:/data/SW_RACER/race-view-split-tail.txt") >= 0;
    const uint32_t entry = view.split_game_tail ? VIEW_CALL : VIEW_ENTRY;
    const uint8_t expected_occlusion[] = {0xe8, 0xdb, 0x7a, 0xfe, 0xff};
    const uint8_t expected_view_call[] = {0xe8, 0x91, 0xe2, 0x03, 0x00};
    const uint8_t *expected = view.split_game_tail ? expected_view_call : expected_occlusion;
    uint8_t actual[sizeof(expected_view_call)];
    uc_hook hook;
    if (uc_mem_read(guest, entry, actual, sizeof(actual)) != UC_ERR_OK
        || memcmp(expected, actual, sizeof(actual))
        || uc_hook_add(guest, &hook, UC_HOOK_CODE, enter_view, NULL, entry, entry) != UC_ERR_OK
        || (view.split_game_tail && uc_hook_add(guest, &hook, UC_HOOK_CODE, leave_view, NULL,
            VIEW_RETURN, VIEW_RETURN) != UC_ERR_OK)
        || uc_hook_add(guest, &hook, UC_HOOK_CODE, leave_view, NULL, NEXT_TICK, NEXT_TICK) != UC_ERR_OK
        || uc_hook_add(guest, &hook, UC_HOOK_CODE, leave_view, NULL, RACE_TEARDOWN, RACE_TEARDOWN) != UC_ERR_OK) return false;

    view.trace = sceIoRemove("ux0:/data/SW_RACER/race-view-dependencies.txt") >= 0;
    view.private_state = sceIoRemove("ux0:/data/SW_RACER/race-view-private-hud.txt") >= 0;
    view.private_execution = sceIoRemove("ux0:/data/SW_RACER/race-view-native-dispatch.txt") >= 0;
    view.direct_devices = sceIoRemove("ux0:/data/SW_RACER/race-view-direct-devices.txt") >= 0;
    view.keep_guest_owner = sceIoRemove("ux0:/data/SW_RACER/race-view-guest-owner.txt") >= 0 && view.private_execution;
    view.request_fast_owner = sceIoRemove("ux0:/data/SW_RACER/race-view-fast-owner.txt") >= 0 && view.private_execution;
    if (view.request_fast_owner) view.game_owner_key = race_view_tls_key();
    if (view.keep_guest_owner) {
        view.guest_done = sceKernelCreateSema("RacerViewGuestDone", 0, 0, 1, NULL);
        if (view.guest_done < 0) return false;
    }
    view.private_stack = sceIoRemove("ux0:/data/SW_RACER/race-view-private-stack.txt") >= 0;
#if RACE_VIEW_MEMORY_HOOK
    race_view_memory_enabled = sceIoRemove("ux0:/data/SW_RACER/race-view-memory-trace.txt") >= 0;
#else
    if (sceIoRemove("ux0:/data/SW_RACER/race-view-memory-trace.txt") >= 0)
        fputs("race_view_memory=not_built (RACE_VIEW_MEMORY_HOOK=0)\n", log);
#endif
    view.early_game_outputs = sceIoRemove("ux0:/data/SW_RACER/race-view-game-outputs.txt") >= 0
        && view.private_state && view.private_execution && view.direct_devices;
    if (view.private_stack && view.private_execution)
        fputs("race_view_guest_stack=private_window\n", log);
    if (view.direct_devices && view.private_execution)
        fputs("race_view_device_calls=direct_native_adapters\n", log);
    if (view.private_execution)
        fputs("race_view_native_dispatch=private_cpu_x87_return_stack_failure\n", log);
    if (view.private_state) {
        static const uint32_t original_entries[] = {RNG, HUD_MAP_DRAW, HUD_TEXT_DRAW};
        for (unsigned i = 0; i < sizeof(original_entries) / sizeof(*original_entries); ++i) {
            if (uc_hook_add(guest, &hook, UC_HOOK_CODE, original_private_operand, NULL,
                    original_entries[i], original_entries[i]) != UC_ERR_OK) return false;
        }
    }

    if (view.trace && uc_hook_add(guest, &hook, UC_HOOK_CODE, trace_original_rng, NULL, RNG, RNG) != UC_ERR_OK)
        return false;
    view.worker = sceKernelCreateThread("RacerSerialView", serial_worker,
        sceKernelGetThreadCurrentPriority(), 0x40000, 0, 0x40000, NULL);
    if (view.worker < 0) return false;
    if (sceKernelStartThread(view.worker, 0, NULL) < 0) {
        sceKernelDeleteThread(view.worker);
        view.worker = -1;
        return false;
    }
    if (view.request_fast_owner && sceKernelWaitSema(view.done, 1, NULL) < 0) return false;
    fprintf(log, "race_view_thread_storage mode=%s game=%d view=%d\n",
        view.fast_owner ? "arm_thread_pointer" : "vita_thread_id", view.game_thread, view.worker);
    view.enabled = true;
    fputs(view.split_game_tail
        ? "race_view_serial=enabled guest_memory=exclusive_live stages=viewport_world_hud continuation=original_game_thread\n"
        : "race_view_serial=enabled guest_memory=exclusive_live stages=viewport_world_hud_outer_lists\n", log);
    return true;
}

bool race_view_serial_pending(void)
{
    return view.pending;
}

static void capture_pods(ViewWork *work)
{
    view.pods = (WorldViewPods){0};
    work->pods_ready = world_renderer_capture_pods(&view.pods);
    view.captured_pod_snapshots += work->pods_ready;
}

bool race_view_serial_run(uint32_t *resume)
{
    if (!view.pending) return false;
    view.pending = false;
    const uint32_t entry = view.split_game_tail ? VIEW_CALL : VIEW_ENTRY;
    *resume = entry;
    const uint64_t began = sceKernelGetSystemTimeWide();
    ViewWork input = {.frame = race_tick_boonta_frame(), .load = race_drive_load_count(),
        .render_frame = render_thread_last_frame() + 1, .entry = entry};
    if (uc_reg_read(view.guest, UC_X86_REG_ESP, &input.entry_stack) != UC_ERR_OK
        || !read_word(view.guest, CAMERA, &input.camera)
        || !read_word(view.guest, TRACK_ROOT, &input.track_root) || !input.track_root
        || uc_context_save(view.guest, view.registers) != UC_ERR_OK) {
        // No callback has run. Let the original producer proceed once.
        view.enabled = false;
        ++view.bypassed;
        return true;
    }
    capture_pods(&input);
    capture_private_state();
    input.captured = sceKernelGetSystemTimeWide();
    input.capture_us = input.captured - began;
    view.input = input;
    measure_dependency(view.guest, 'P', entry, false);
    if (!publish_game_outputs(view.guest)) return false;
    if (view.game_outputs.published) measure_dependency(view.guest, 'E', entry, false);
    if (sceKernelSignalSema(view.ready, 1) < 0 || !wait_for_view()) {
        restore_game_outputs(view.guest);
        return false;
    }
    ViewSample sample = view.result;
    sample.joined = sceKernelGetSystemTimeWide();
    if (view.recorded < MAX_SAMPLES) view.samples[view.recorded++] = sample;
    ++view.views;
    if (!sample.complete) {
        restore_game_outputs(view.guest);
        return false;
    }
    if (!validate_game_outputs(view.guest) || !commit_random(view.guest) || !commit_map(view.guest)) return false;
    measure_dependency(view.guest, 'F', sample.resume, false);
    *resume = sample.resume;
    if (view.split_game_tail && *resume == VIEW_RETURN) ++view.split_admitted;
    else if (*resume != DISPLAY_UPDATE && *resume != view.flip_thunk) ++view.interrupted;
    return true;
}

bool race_view_serial_replay(unsigned frame)
{
    if (!view.enabled || !render_thread_producer()) return false;
    if (uc_context_save(view.guest, view.registers) != UC_ERR_OK) return false;
    view.input = (ViewWork){.replay = true, .frame = frame, .load = race_drive_load_count()};
    capture_pods(&view.input);
    capture_private_state();
    if (sceKernelSignalSema(view.ready, 1) < 0 || !wait_for_view()) return false;
    fprintf(view.report, "race_view_replay_sample frame=%u cpu=%d elapsed_us=%" PRIu64 " complete=%u\n",
        frame, view.result.cpu, view.result.ended - view.result.began, view.result.complete);
    return view.result.complete && commit_random(view.guest) && commit_map(view.guest);
}

void race_view_serial_close(void)
{
    if (!view.opened) return;
    view.enabled = false;
    if (view.worker >= 0) {
        view.stopping = true;
        sceKernelSignalSema(view.ready, 1);
        sceKernelWaitThreadEnd(view.worker, NULL, NULL);
        sceKernelDeleteThread(view.worker);
    }
    if (view.ready >= 0) sceKernelDeleteSema(view.ready);
    if (view.done >= 0) sceKernelDeleteSema(view.done);
    if (view.guest_done >= 0) sceKernelDeleteSema(view.guest_done);
    if (view.registers) uc_context_free(view.registers);
    if (view.keep_guest_owner) {
        fprintf(view.report, "race_view_guest_owner thread=%d calls=%u native_stops=%u cache_ops=%u"
            " elapsed_us=%" PRIu64 " wrong_thread=%u\n", view.game_thread, view.guest_requests, view.guest_region_stops,
            view.guest_cache_requests, view.guest_execution_us, view.guest_unexpected_thread);
    }
    if (race_view_memory_enabled) {
        for (unsigned sample = 0; sample < sizeof(memory_samples) / sizeof(*memory_samples); ++sample) {
            const ViewMemorySample *trace = &memory_samples[sample];
            fprintf(view.report, "race_view_memory frame=%u load=%u next_tick=%u worker_complete=%u"
                " tick_complete=%u native_calls=%u host_calls=%u dropped=%u\n",
                trace->frame, trace->load, trace->next_tick, trace->worker_complete, trace->tick_complete,
                trace->native_accesses, trace->host_accesses, trace->dropped);
            for (unsigned page = 0; page < VIEW_MEMORY_PAGE_SLOTS; ++page) {
                const ViewMemoryPage *entry = &trace->pages[page];
                if (!entry->page_tag) continue;
                fprintf(view.report, "race_view_memory_page frame=%u base=%08" PRIx32 " access=%02x\n",
                    trace->frame, (entry->page_tag - 1) << VIEW_MEMORY_PAGE_SHIFT, entry->access);
            }
        }
    }
    if (view.split_game_tail)
        fprintf(view.report, "race_view_game_continuation admitted=%u original=%u entry=%08x resume=%08x\n",
            view.split_admitted, view.split_original, VIEW_CALL, VIEW_RETURN);
    for (unsigned i = 0; i < view.recorded; ++i) {
        const ViewSample *sample = &view.samples[i];
        const ViewWork *input = &sample->input;
        fprintf(view.report, "race_view_serial_frame frame=%u load=%u render_frame=%u swap=%u cpu=%d"
            " root=%08" PRIx32 " camera=%08" PRIx32 " stack=%08" PRIx32 " capture_us=%" PRIu64
            " capture=%" PRIu64 " begin=%" PRIu64 " end=%" PRIu64 " joined=%" PRIu64
            " resume=%08" PRIx32 " complete=%u\n", input->frame, input->load, input->render_frame,
            render_thread_frame_swap(input->render_frame), sample->cpu, input->track_root, input->camera,
            input->entry_stack, input->capture_us, input->captured, sample->began, sample->ended, sample->joined,
            sample->resume, sample->complete);
        if (view.split_game_tail)
            fprintf(view.report, "race_view_game_tail frame=%u render_frame=%u logical_flip=%" PRIu64
                " next_tick=%u tick_begin=%" PRIu64 " tick_end=%" PRIu64 "\n",
                input->frame, input->render_frame, sample->logical_flip,
                sample->next_tick, sample->tick_begin, sample->tick_end);
        if (!view.private_execution) continue;
        static const char *const phases[] = {"occlusion", "before_scene", "scene", "after_scene", "lists"};
        fprintf(view.report, "race_view_devices frame=%u calls=%u\n", input->frame, sample->direct_devices);
        for (unsigned part = 0; part < sizeof(phases) / sizeof(*phases); ++part) {
            const ViewBridge *bridge = &sample->bridges[part];
            fprintf(view.report, "race_view_bridge frame=%u phase=%s calls=%u first_pc=%08" PRIx32
                " resume=%08" PRIx32 " native_blocks=%u since_handoff_us=%" PRIu64 "\n",
                input->frame, phases[part], bridge->count, bridge->pc, bridge->resume, bridge->native,
                bridge->first ? bridge->first - sample->began : 0);
        }
    }
    for (unsigned i = 0; i < view.dependencies_count; ++i) {
        const ViewDependency *event = &view.dependencies[i];
        fprintf(view.report, "race_view_dependency frame=%u phase=%c arm=%u caller=%08" PRIx32
            " seed=%08" PRIx32 " dots=%u at=%" PRIu64 "\n",
            event->frame, event->phase, event->arm, event->caller, event->seed, event->dots, event->time);
    }
    if (view.trace) fprintf(view.report, "race_view_dependencies count=%u dropped=%u\n",
        view.dependencies_count, view.dependencies_dropped);
    if (view.private_stack) race_tick_report_view_stack(view.report);
    if (view.direct_devices) {
        for (unsigned interface = 0; interface < WIN32_DRAW_INTERFACE_COUNT; ++interface) {
            for (unsigned method = 0; method < WIN32_DRAW_METHOD_SLOTS; ++method) {
                if (view.device_counts[interface][method])
                    fprintf(view.report, "race_view_native_com interface=%u method=%s calls=%u\n", interface,
                        win32_draw_method_name(interface, method), view.device_counts[interface][method]);
            }
        }
    }
    if (view.private_state) fprintf(view.report, "race_view_private_hud random_advances=%u random_commits=%u"
        " map_reads=%u map_commits=%u random_fallbacks=%u map_fallbacks=%u\n", view.random_advances,
        view.random_commits, view.map_reads, view.map_commits, view.random_fallbacks, view.map_fallbacks);
    if (view.outputs_published || view.outputs_restored)
        fprintf(view.report, "race_view_game_outputs published=%u verified=%u restored=%u\n",
            view.outputs_published, view.outputs_verified, view.outputs_restored);
    fprintf(view.report, "race_view_pod_inputs captured=%u adopted=%u bytes=%" PRIu32 "\n",
        view.captured_pod_snapshots, view.used_pod_snapshots, (uint32_t)sizeof(view.pods));
    fprintf(view.report, "race_view_serial_total views=%u skipped_before_entry=%u transition=%u recorded=%u\n",
        view.views, view.bypassed, view.interrupted, view.recorded);
    view.opened = false;
}
