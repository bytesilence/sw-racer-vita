#include "input_latency.h"
#include "gog_start.h"
#include "gpu_timing.h"
#include "render_thread.h"

#include <inttypes.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <stdbool.h>

enum Action { CROSS, CIRCLE, LEFT, RIGHT, STICK_LEFT, STICK_RIGHT, ACTIONS };
enum { SELECT_VEHICLE = 9, SELECTED_VEHICLE = 0x00e295d0,
    POD_THROTTLE = 0x18c, POD_STEER = 0x1f0, MAX_DELAY_MS = 2500, LATENCY_CAPACITY = 4096 };

static _Atomic uint32_t pressed[ACTIONS];
static uint32_t used[ACTIONS];

typedef struct {
    const char *name;
    uint32_t began, presented;
    unsigned display_frame;
} LatencyEvent;

// Only the game thread records and drains these events. The input sampler
// publishes press times separately so recording an event never needs I/O.
static LatencyEvent pending[LATENCY_CAPACITY];
static unsigned pending_count, dropped;

void input_latency_sample(const SceCtrlData *pad, uint32_t now_ms)
{
    static unsigned previous;
    const unsigned current = ((!!(pad->buttons & SCE_CTRL_CROSS)) << CROSS)
        | ((!!(pad->buttons & SCE_CTRL_CIRCLE)) << CIRCLE)
        | ((!!(pad->buttons & SCE_CTRL_LEFT)) << LEFT)
        | ((!!(pad->buttons & SCE_CTRL_RIGHT)) << RIGHT)
        | ((pad->lx < 104) << STICK_LEFT) | ((pad->lx > 152) << STICK_RIGHT);
    const unsigned rising = current & ~previous;
    previous = current;
    for (unsigned i = 0; i < ACTIONS; ++i) {
        if (rising & (1u << i)) {
            atomic_store_explicit(&pressed[i], now_ms, memory_order_relaxed);
        }
    }
}

static uint32_t press_time(enum Action action, uint32_t now)
{
    const uint32_t began = atomic_load_explicit(&pressed[action], memory_order_relaxed);
    return began && began != used[action] && now - began <= MAX_DELAY_MS ? began : 0;
}

static void print_event(FILE *log, LatencyEvent event)
{
    fprintf(log, "input_latency action=%s pressed_ms=%" PRIu32 " presented_ms=%" PRIu32 " elapsed_ms=%" PRIu32 "\n",
        event.name, event.began, event.presented, event.presented - event.began);
}

static void record_event(LatencyEvent event)
{
    if (pending_count < LATENCY_CAPACITY) {
        pending[pending_count++] = event;
    } else {
        ++dropped;
    }
}

static void report_action(enum Action action, const char *name, uint32_t now)
{
    const uint32_t began = press_time(action, now);
    if (began) {
        used[action] = began;
        const unsigned display_frame = gog_isolated_saves && !gog_headless_benchmark ? gpu_timing_game_frame() : 0;
        record_event((LatencyEvent){.name = name, .began = began, .presented = now, .display_frame = display_frame});
    }
}

void input_latency_drain(FILE *log)
{
    unsigned pending_display = 0;
    const uint32_t now = pending_count ? sceKernelGetSystemTimeWide() / 1000 : 0;
    for (unsigned i = 0; i < pending_count; ++i) {
        const LatencyEvent event = pending[i];
        if (event.display_frame) {
            uint64_t scanned;
            int32_t blank;
            if (gpu_timing_input_scanout(event.display_frame, &scanned, &blank)) {
                const uint32_t ms = (uint32_t)(scanned / 1000);
                fprintf(log, "input_scanout action=%s frame=%u vcount=%" PRId32
                    " elapsed_ms=%" PRIu32 " at_us=%" PRIu64 "\n", event.name, gpu_timing_resolve_input_frame(event.display_frame), blank,
                    ms - event.began, scanned);
            } else if (now - event.presented < 1000) {
                pending[pending_display++] = event;
                continue;
            } else {
                fprintf(log, "input_scanout_unmatched action=%s frame=%u\n", event.name, event.display_frame);
            }
        }
        print_event(log, event);
    }
    if (dropped) fprintf(log, "input_latency_dropped=%u\n", dropped);
    pending_count = pending_display;
    dropped = 0;
}

void input_latency_benchmark(FILE *log, unsigned frame, bool immediate)
{
    const uint64_t start = sceKernelGetSystemTimeWide();
    const uint32_t now = (uint32_t)(start / 1000);
    const LatencyEvent event = {.name = "race_steering", .began = now - 100, .presented = now};
    int status = 0;
    uint64_t flush_us = 0;
    if (immediate) {
        print_event(log, event);
        const uint64_t flush_start = sceKernelGetSystemTimeWide();
        status = fflush(log);
        flush_us = sceKernelGetSystemTimeWide() - flush_start;
    } else {
        record_event(event);
    }
    const uint64_t elapsed_us = sceKernelGetSystemTimeWide() - start;
    fprintf(log, "input_log_benchmark frame=%u mode=%s elapsed_us=%" PRIu64 " flush_us=%" PRIu64 " status=%d\n",
        frame, immediate ? "immediate" : "buffered", elapsed_us, flush_us, status);
}

void input_latency_present(uc_engine *uc, int32_t screen, uint32_t pod)
{
    static int32_t previous_screen = -1, previous_vehicle = -1;
    static uint32_t previous_pod;
    static bool previous_throttle;
    static int previous_turn;
    const uint32_t now = (uint32_t)(sceKernelGetSystemTimeWide() / 1000);

    if (previous_screen >= 0 && screen >= 0 && screen != previous_screen) {
        const uint32_t back = press_time(CIRCLE, now), confirm = press_time(CROSS, now);
        if (back && (!confirm || now - back < now - confirm)) {
            report_action(CIRCLE, "menu_back", now);
        } else {
            report_action(CROSS, "menu_confirm", now);
        }
    }
    int32_t vehicle = -1;
    if (screen == SELECT_VEHICLE && uc_mem_read(uc, SELECTED_VEHICLE, &vehicle, sizeof(vehicle)) == UC_ERR_OK
        && previous_screen == screen && previous_vehicle >= 0 && vehicle != previous_vehicle) {
        report_action(vehicle > previous_vehicle ? RIGHT : LEFT, "menu_vehicle", now);
    }
    previous_screen = screen;
    previous_vehicle = vehicle;

    float throttle, turn;
    if (pod && uc_mem_read(uc, pod + POD_THROTTLE, &throttle, sizeof(throttle)) == UC_ERR_OK
        && uc_mem_read(uc, pod + POD_STEER, &turn, sizeof(turn)) == UC_ERR_OK) {
        const bool accelerating = throttle >= 0.5f;
        const int direction = (turn > 0.5f) - (turn < -0.5f);
        if (pod == previous_pod) {
            if (accelerating && !previous_throttle) {
                report_action(CROSS, "race_throttle", now);
            }
            if (direction && direction != previous_turn) {
                report_action(direction > 0 ? STICK_LEFT : STICK_RIGHT, "race_steering", now);
            }
        }
        previous_throttle = accelerating;
        previous_turn = direction;
    }
    previous_pod = pod;
}
