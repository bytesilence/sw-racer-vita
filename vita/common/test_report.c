#include "test_report.h"

#include <errno.h>
#include <string.h>

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/power.h>
#include <psp2/rtc.h>

#define USB_REPORT_DIR "uma0:/Transfer/SW_RACER"
#define FALLBACK_REPORT_DIR "ux0:/data"
#define COMPLETION_FILE FALLBACK_REPORT_DIR "/" VITA_TEST_VPK_STEM ".completed"
#define GAME_DIR "ux0:/data/SW_RACER"
#define GAME_REPORT_DIR GAME_DIR "/logs"

bool open_vita_test_report_internal;

static const struct {
    const char *name;
    int (*read)(void);
    int (*write)(int);
    int target;
} test_clocks[] = {
    {"cpu", scePowerGetArmClockFrequency, scePowerSetArmClockFrequency, 500},
    {"gpu", scePowerGetGpuClockFrequency, scePowerSetGpuClockFrequency, 222},
    {"bus", scePowerGetBusClockFrequency, scePowerSetBusClockFrequency, 222},
    {"xbar", scePowerGetGpuXbarClockFrequency, scePowerSetGpuXbarClockFrequency, 166},
};

static int set_test_clock(FILE *file, const char *phase, unsigned index, int target)
{
    int status = test_clocks[index].read() == target ? 0 : test_clocks[index].write(target);
    int observed = test_clocks[index].read();
    fprintf(file, "clock_%s device=%s target_mhz=%d observed_mhz=%d status=%d\n",
        phase, test_clocks[index].name, target, observed, status);
    return observed;
}

static FILE *open_report_at(VitaTestReport *report, const char *directory, const char *timestamp,
    char *buffer, size_t size)
{
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        char suffix[4] = "";
        if (attempt != 0) {
            snprintf(suffix, sizeof(suffix), "-%02u", attempt);
        }
        int length = snprintf(report->path, sizeof(report->path), "%s/%s_%s%s.txt",
            directory, VITA_TEST_VPK_STEM, timestamp, suffix);
        if (length < 0 || (size_t)length >= sizeof(report->path)) {
            return NULL;
        }

        FILE *file = fopen(report->path, "wx");
        if (file == NULL) {
            if (errno == EEXIST) {
                continue;
            }
            return NULL;
        }
        const bool buffered = buffer && setvbuf(file, buffer, _IOFBF, size) == 0;
        if (fprintf(file, "report_path=%s\n", report->path) < 0
            || (buffer && fprintf(file, "report_buffer=%u\n", buffered ? (unsigned)size : 0) < 0)
            || fflush(file) != 0) {
            fclose(file);
            return NULL;
        }
        return file;
    }
    return NULL;
}

#if VITA_GOG_RACE_PLAY
// Only files with the name of a report and only in the folder made for them. The time stamp in the name gives the order.
static void remove_old_reports(void)
{
    enum { GAME_REPORTS = 20, NAME = 64 };
    static const char stem[] = VITA_TEST_VPK_STEM "_";
    for (unsigned pass = 0; pass < 200; ++pass) {
        const SceUID directory = sceIoDopen(GAME_REPORT_DIR);
        if (directory < 0) return;
        char oldest[NAME] = "";
        unsigned count = 0;
        SceIoDirent entry;
        for (memset(&entry, 0, sizeof(entry)); sceIoDread(directory, &entry) > 0; memset(&entry, 0, sizeof(entry))) {
            if (strncmp(entry.d_name, stem, sizeof(stem) - 1) || strlen(entry.d_name) >= NAME) continue;
            if (!count++ || strcmp(entry.d_name, oldest) < 0) strcpy(oldest, entry.d_name);
        }
        sceIoDclose(directory);
        char path[sizeof(GAME_REPORT_DIR) + NAME];
        if (count < GAME_REPORTS) return;
        snprintf(path, sizeof(path), "%s/%s", GAME_REPORT_DIR, oldest);
        if (sceIoRemove(path) < 0) return;
    }
}
#endif

void open_vita_test_report(VitaTestReport *report)
{
    open_vita_test_report_buffered(report, NULL, 0);
}

void open_vita_test_report_buffered(VitaTestReport *report, char *buffer, size_t size)
{
    *report = (VitaTestReport){0};
    SceDateTime local_time;
    if (sceRtcGetCurrentClockLocalTime(&local_time) < 0) {
        return;
    }
    char timestamp[32];
    int length = snprintf(timestamp, sizeof(timestamp), "%04u-%02u-%02u_%02u-%02u-%02u",
        (unsigned)local_time.year, (unsigned)local_time.month, (unsigned)local_time.day,
        (unsigned)local_time.hour, (unsigned)local_time.minute, (unsigned)local_time.second);
    if (length < 0 || (size_t)length >= sizeof(timestamp)) {
        return;
    }

    // Existing directories are fine. The file open checks access to the mount.
    if (!open_vita_test_report_internal) {
        sceIoMkdir("uma0:/Transfer", 0777);
        sceIoMkdir(USB_REPORT_DIR, 0777);
        report->file = open_report_at(report, USB_REPORT_DIR, timestamp, buffer, size);
    }
#if VITA_GOG_RACE_PLAY
    // A Vita without uma0: the logs go next to the game files, the newest GAME_REPORTS stay.
    if (report->file == NULL) {
        sceIoMkdir(GAME_DIR, 0777);
        sceIoMkdir(GAME_REPORT_DIR, 0777);
        remove_old_reports();
        report->file = open_report_at(report, GAME_REPORT_DIR, timestamp, buffer, size);
    }
#endif
    if (report->file == NULL) {
        sceIoMkdir(FALLBACK_REPORT_DIR, 0777);
        report->file = open_report_at(report, FALLBACK_REPORT_DIR, timestamp, buffer, size);
    }
    if (report->file == NULL) {
        return;
    }
    for (unsigned i = 0; i < sizeof(test_clocks) / sizeof(test_clocks[0]); ++i) {
        report->previous_clocks[i] = test_clocks[i].read();
    }
    for (unsigned i = 0; i < sizeof(test_clocks) / sizeof(test_clocks[0]); ++i) {
        if (set_test_clock(report->file, "test", i, test_clocks[i].target) != test_clocks[i].target && i == 0) {
            set_test_clock(report->file, "fallback", i, 444);
        }
    }
    fflush(report->file);
}

bool finish_vita_test_report(VitaTestReport *report)
{
    if (report->file == NULL) {
        return false;
    }
    for (unsigned i = 0; i < sizeof(test_clocks) / sizeof(test_clocks[0]); ++i) {
        if (report->previous_clocks[i] > 0) {
            set_test_clock(report->file, "restore", i, report->previous_clocks[i]);
        }
    }
    bool saved = !ferror(report->file);
    saved = fclose(report->file) == 0 && saved;
    if (!saved) {
        return false;
    }

#if VITA_GOG_RELEASE
    // Release builds: no agent watches, and the file would only grow.
    return true;
#endif
    // The agent watches this path before launch. Append only after closing the report.
    sceIoMkdir(FALLBACK_REPORT_DIR, 0777);
    FILE *completion = fopen(COMPLETION_FILE, "a");
    if (completion == NULL) {
        return false;
    }
    int written = fprintf(completion, "\nreport_path=%s\nreport_complete=1\n", report->path);
    return fclose(completion) == 0 && written >= 0;
}
