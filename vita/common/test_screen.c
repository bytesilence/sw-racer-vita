#include "test_screen.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

enum {
    WIDTH = 480,
    HEIGHT = 272,
    PITCH = 512,
    CDRAM_ALIGNMENT = 256 * 1024,
    BUFFER_SIZE = PITCH * HEIGHT * sizeof(uint32_t),
    ALLOCATION_SIZE = (BUFFER_SIZE + CDRAM_ALIGNMENT - 1) / CDRAM_ALIGNMENT * CDRAM_ALIGNMENT,
    RESULT_SCREEN_US = 20000000,
};

static void fill(uint32_t *pixels, uint32_t color)
{
    for (int i = 0; i < PITCH * HEIGHT; ++i) {
        pixels[i] = color;
    }
}

int run_vita_test(VitaTestStatus (*run_and_report)(void))
{
    SceUID memory = sceKernelAllocMemBlock(
        "VitaTestDisplay", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, ALLOCATION_SIZE, NULL);
    if (memory < 0) {
        return 1;
    }
    void *base = NULL;
    if (sceKernelGetMemBlockBase(memory, &base) < 0) {
        sceKernelFreeMemBlock(memory);
        return 1;
    }

    fill(base, 0xff804428);
    SceDisplayFrameBuf frame = {
        .size = sizeof(frame), .base = base, .pitch = PITCH,
        .pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8, .width = WIDTH, .height = HEIGHT,
    };
    if (sceDisplaySetFrameBuf(&frame, SCE_DISPLAY_SETBUF_NEXTFRAME) < 0) {
        sceKernelFreeMemBlock(memory);
        return 1;
    }
    sceDisplayWaitSetFrameBuf();

    VitaTestStatus status = run_and_report();
    const uint32_t colors[] = {
        [TEST_FAILED] = 0xff3030c0,
        [TEST_REPORT_FAILED] = 0xff27bde8,
        [TEST_PASSED] = 0xff4ab128,
    };
    fill(base, colors[status]);
    sceDisplaySetFrameBuf(&frame, SCE_DISPLAY_SETBUF_IMMEDIATE);

    const uint64_t shown_at = sceKernelGetProcessTimeWide();
    bool timed_out = true;
    while (sceKernelGetProcessTimeWide() - shown_at < RESULT_SCREEN_US) {
        SceCtrlData pad = {0};
        if (sceCtrlPeekBufferPositive(0, &pad, 1) > 0 && (pad.buttons & SCE_CTRL_START) != 0) {
            timed_out = false;
            break;
        }
        sceKernelDelayThread(16000);
    }

    if (sceDisplaySetFrameBuf(NULL, SCE_DISPLAY_SETBUF_IMMEDIATE) >= 0) {
        sceKernelFreeMemBlock(memory);
    }
    if (timed_out) {
        scePowerRequestDisplayOff();
    }
    return status == TEST_PASSED ? 0 : 1;
}
