#include "gog_start.h"
#include "test_report.h"
#include "test_screen.h"
#ifndef VITA_GOG_RELEASE
#define VITA_GOG_RELEASE 0
#endif
#if VITA_GOG_RELEASE
#include "release_check.h"
#endif
#ifndef VITA_GOG_BUILD_VERSION
#define VITA_GOG_BUILD_VERSION "unknown"
#endif
#ifndef VITA_GOG_RELEASE_NAME
#define VITA_GOG_RELEASE_NAME ""
#endif
#if VITA_GOG_RACE_PLAY
#include "input_latency.h"
#include "race_report.h"
#include "win32_files.h"
#include "win32_input.h"
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#endif

#include <inttypes.h>
#include <stdint.h>
#include <string.h>

#include <psp2/kernel/error.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

// The PE image, committed guest heaps, and decoded textures share this heap.
unsigned int _newlib_heap_size_user = 96 * 1024 * 1024;
// 08.53: 2 MB main thread stack (was the 256 KB default). race_native.c puts
// its fiber stacks into the unused low end, inside the thread's own stack.
// vita-elf-create reads the symbol; race_native.c references it so that
// --gc-sections keeps it (08.53 lost it and stayed at 256 KB).
unsigned int sceUserMainThreadStackSize __attribute__((used)) = 2 * 1024 * 1024;

#if VITA_GOG_RACE_PLAY
bool gog_headless_benchmark;
bool gog_benchmark_play_defaults;
bool gog_isolated_saves;
bool gog_diagnostics;
static bool benchmark_display_on;
#endif

static int keep_display_on(SceSize size, void *args)
{
    (void)size;
    const SceUID stop = *(const SceUID *)args;
    int result;
    uint64_t tick_due = 0;
    do {
        const uint64_t now = sceKernelGetSystemTimeWide();
        if (now >= tick_due) {
            sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);
#if VITA_GOG_RACE_PLAY
            if (!gog_headless_benchmark || benchmark_display_on)
#endif
            {
                sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_OLED_OFF);
                sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_OLED_DIMMING);
            }
            tick_due = now + 1000000;
        }
#if VITA_GOG_RACE_PLAY
        SceCtrlData pad;
        if (sceCtrlPeekBufferPositive(0, &pad, 1) > 0) {
            input_latency_sample(&pad, (uint32_t)(now / 1000));
            win32_input_capture(&pad);
        }
        unsigned int interval_us = 8000;
#else
        unsigned int interval_us = 1000000;
#endif
        result = sceKernelWaitEventFlag(stop, 1, SCE_EVENT_WAITOR, NULL, &interval_us);
    } while ((uint32_t)result == SCE_KERNEL_ERROR_WAIT_TIMEOUT);
    return result;
}

static VitaTestStatus run_and_report(int display_worker_status, int keyboard_capture_status)
{
    // Game files and saves: uma0: on the test Vita, ux0:data/SW_RACER everywhere else. Marker data-from-ux0 (tests): ux0 in any case.
#if VITA_GOG_RELEASE
    // Release builds: game files and logs only in ux0:data/SW_RACER (logs/ keeps the newest 20).
    open_vita_test_report_internal = true;
#else
    open_vita_test_report_internal = sceIoRemove("ux0:/data/SW_RACER/data-from-ux0.txt") >= 0;
#endif
    const char *path = "uma0:/Transfer/SW_RACER/SWEP1RCR.EXE";
    FILE *exe = open_vita_test_report_internal ? NULL : fopen(path, "rb");
    if (exe == NULL) {
        path = "ux0:/data/SW_RACER/SWEP1RCR.EXE";
        exe = fopen(path, "rb");
    }

    VitaTestReport report;
#if VITA_GOG_RACE_PLAY
    static char report_buffer[64 * 1024];
    if (sceIoRemove("ux0:/data/SW_RACER/report-buffer.txt") >= 0 || !gog_headless_benchmark) {
        open_vita_test_report_buffered(&report, report_buffer, sizeof(report_buffer));
    } else
#endif
    {
        open_vita_test_report(&report);
    }
    if (report.file == NULL) {
        if (exe != NULL) {
            fclose(exe);
        }
        return TEST_REPORT_FAILED;
    }
    FILE *log = report.file;
#if VITA_GOG_RACE_PLAY
    // Normal play too: the log reaches the card through a background writer, not from the race thread.
    log = race_report_open(log);
    gog_diagnostics = sceIoRemove("ux0:/data/SW_RACER/log-full.txt") >= 0 || gog_isolated_saves || gog_headless_benchmark;
    race_report_play(!gog_diagnostics);
    race_report_thin((gog_isolated_saves || gog_headless_benchmark) && sceIoRemove("ux0:/data/SW_RACER/log-every-picture.txt") < 0);
#endif
    fprintf(log, "racer_version=%s build=%s release=%d\n", VITA_GOG_RELEASE ? VITA_GOG_RELEASE_NAME : "test",
        VITA_GOG_BUILD_VERSION, VITA_GOG_RELEASE ? 1 : 0);
    fprintf(log, "input=%s\npower_display_worker=%d\n", path, display_worker_status);
#if VITA_GOG_RACE_PLAY
    fprintf(log, "keyboard_capture_status=%d\n", keyboard_capture_status);
    if (gog_headless_benchmark) {
        fprintf(log, "benchmark_display=%s\n", benchmark_display_on ? "on" : "off");
        if (gog_benchmark_play_defaults) fputs("benchmark_renderer=play_defaults\n", log);
    }
#else
    (void)keyboard_capture_status;
#endif
#if VITA_GOG_RACE_PLAY && !VITA_GOG_RELEASE
    if (sceIoRemove("ux0:/data/SW_RACER/copy-data-to-ux0.txt") >= 0) {
        unsigned failed = 0;
        const uint64_t began = sceKernelGetSystemTimeWide();
        const unsigned copied = win32_files_copy_tree("uma0:/Transfer/SW_RACER/data", "ux0:/data/SW_RACER/data", &failed);
        fprintf(log, "copy_data_to_ux0 files=%u failed=%u us=%" PRIu64 "\n", copied, failed, sceKernelGetSystemTimeWide() - began);
        fflush(log);
    }
#endif
    bool passed = run_gog_start(exe, log, path);
    if (exe != NULL) {
        fclose(exe);
    }
#if VITA_GOG_RACE_PLAY
    input_latency_drain(log);
#endif
    fprintf(log, "result=%s\n", passed ? "PASS" : "FAIL");
#if VITA_GOG_RACE_PLAY
    const bool trace_saved = race_report_close(log);
#else
    const bool trace_saved = true;
#endif
    const bool saved = finish_vita_test_report(&report) && trace_saved;
    if (!passed) {
        return TEST_FAILED;
    }
    return saved ? TEST_PASSED : TEST_REPORT_FAILED;
}

int main(void)
{
#if VITA_GOG_RACE_PLAY && VITA_GOG_RELEASE
    // Release builds: no test runs. The test markers are not read, the saves are always the player's own, and the game
    // first checks its files and the shader compiler (a message says what is missing).
    scePowerRequestDisplayOn();
    if (!release_check_start()) return 1;
#elif VITA_GOG_RACE_PLAY
    static const char headless_test_path[] = "ux0:/data/SW_RACER/headless-benchmark.txt";
    static const char visible_test_path[] = "ux0:/data/SW_RACER/isolated-visible.txt";
    SceIoStat marker;
    gog_headless_benchmark = sceIoGetstat(headless_test_path, &marker) >= 0;
    const bool visible_test = sceIoGetstat(visible_test_path, &marker) >= 0;
    if (gog_headless_benchmark) {
        char mode[4];
        FILE *request = fopen(headless_test_path, "rb");
        if (request) {
            benchmark_display_on = fgets(mode, sizeof(mode), request) && !strcmp(mode, "on ");
            fclose(request);
        }
    }
    if ((gog_headless_benchmark && sceIoRemove(headless_test_path) < 0)
        || (visible_test && sceIoRemove(visible_test_path) < 0)) {
        scePowerRequestDisplayOff();
        return 1;
    }
    gog_isolated_saves = visible_test || gog_headless_benchmark;
    gog_benchmark_play_defaults = gog_headless_benchmark
        && sceIoRemove("ux0:/data/SW_RACER/benchmark-play-defaults.txt") >= 0;
    if (gog_headless_benchmark && !benchmark_display_on) {
        scePowerRequestDisplayOff();
    } else {
        scePowerRequestDisplayOn();
    }
#else
    scePowerRequestDisplayOn();
#endif
#if VITA_GOG_RACE_PLAY
    const int keyboard_capture_status = win32_input_capture_start();
#else
    const int keyboard_capture_status = 0;
#endif
    SceUID stop = sceKernelCreateEventFlag("RacerDisplayStop", 0, 0, NULL);
    SceUID worker = stop < 0 ? stop : sceKernelCreateThread(
        "RacerDisplay", keep_display_on, sceKernelGetThreadCurrentPriority(), 0x4000, 0,
        SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT, NULL);
    const int worker_status = worker < 0 ? worker : sceKernelStartThread(worker, sizeof(stop), &stop);

    const VitaTestStatus status = run_and_report(worker_status, keyboard_capture_status);

    if (worker_status >= 0) {
        sceKernelSetEventFlag(stop, 1);
        sceKernelWaitThreadEnd(worker, NULL, NULL);
    }
    if (worker >= 0) {
        sceKernelDeleteThread(worker);
    }
    if (stop >= 0) {
        sceKernelDeleteEventFlag(stop);
    }
#if VITA_GOG_RACE_PLAY
    win32_input_capture_stop();
    // Display off at the end only after test runs (agent, OLED rule). After the normal game the Vita stays on like after any
    // other app; turning it off sent the Slim to the lock screen (user, 16 December 2026).
    if (gog_isolated_saves) scePowerRequestDisplayOff();
#else
    scePowerRequestDisplayOff();
#endif
    return status == TEST_PASSED ? 0 : 1;
}
