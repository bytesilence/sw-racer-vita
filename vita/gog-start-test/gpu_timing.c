#include "gpu_timing.h"
#include "render_thread.h"
#include "race_report.h"

#include <inttypes.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/vita-profile.h>
#include <vitaGL.h>

// The linked VitaGL revision connects this fragment notification to each EndScene.
extern SceGxmNotification query_fence;
extern unsigned int vsync_interval;

// A frame can produce several fragment notifications. The long Ando
// benchmark reached 39744 observations before the end of the third lap.
enum { FRAME_CAPACITY = 9216, DISPLAY_CAPACITY = GPU_TIMING_DISPLAY_CAPACITY, NOTIFICATION_CAPACITY = 65536 };
#define RENDER_FRAME_TOKEN UINT32_C(0x80000000)

typedef struct {
    uint64_t started, ended, submitted, end_scene_us, queue_us, vblank_us;
    uint64_t gpu_buffer_wait_us;
    uint32_t fence, completed_before, completed_after;
    uint32_t used_vram, used_ram;
    unsigned end_scene_calls, queue_calls, vblank_calls, buffer_wait_calls;
} FrameTiming;

typedef struct {
    uint64_t observed;
    uint32_t fence;
} Observation;

static FrameTiming frames[FRAME_CAPACITY], overflow_swap;
static struct { uint64_t started, submitted; uint32_t fence; } late_swaps[DISPLAY_CAPACITY - FRAME_CAPACITY];
static Observation observations[NOTIFICATION_CAPACITY];
static _Atomic(FrameTiming *) swapping;
static bool requested, no_vblank, visible_race_trace, jit_race_trace, active_capture;
// 11.56: asking vitaGL for its free memory after each swap took about 8 ms on CPU0. The picture was handed back that much later, and the
// next flip of the game thread waited for it, only in tests with GPU timing. The lines now repeat the last values of the stage samples
// (vita_graphics.c sample_graphics_stage). Marker gpu-memory-every-picture: after every swap, as until 11.55.
static bool memory_every_swap;
static uint32_t memory_vram, memory_ram;
enum { VISIBLE_RACE_WINDOW = 136 };
typedef struct {
    UnicornVitaProfile totals;
    uint64_t at;
} JitRaceFrame;
static JitRaceFrame jit_frames[VISIBLE_RACE_WINDOW], jit_load;
static SceUID graphics_thread;
static unsigned spans, swaps, last_queued_swap;
static unsigned dropped_observations;
static SceUID worker = -1;
static atomic_bool stop;
static volatile unsigned *notification;
static uint32_t last_fragment;

static struct {
    uint64_t queued;
    int32_t vcount;
    uintptr_t framebuffer;
} display_frames[DISPLAY_CAPACITY];
static atomic_uint display_count, display_dropped, finished_swaps;
static atomic_bool display_recording;
static uint8_t display_sync[DISPLAY_CAPACITY];
// Published by the serial display callback with display_count. The graphics
// owner drains the queue before reading it and has not queued another frame.
static SceDisplayFrameBuf capture_callback_frame;

enum { DISPLAY_ACTIVATION_CAPACITY = 192 };
typedef struct {
    uint64_t at;
    uintptr_t buffer;
    int32_t vcount, result;
} DisplayActivation;

static DisplayActivation display_activation[DISPLAY_ACTIVATION_CAPACITY];
static struct {
    uint64_t before_us;
    int32_t before_vcount;
} activation_submit[DISPLAY_ACTIVATION_CAPACITY];
static atomic_uint activation_count;
static atomic_bool activation_recording;
static bool activation_requested, activation_reported;
static unsigned activation_first_flip;

// These queries run on the VitaGL context owner after the game queues its image.
unsigned gpu_timing_input_frame(void)
{
    return worker >= 0 && last_queued_swap == swaps ? swaps : 0;
}

unsigned gpu_timing_game_frame(void)
{
    if (worker < 0) return 0;
    if (!render_thread_producer()) return gpu_timing_input_frame();
    const unsigned frame = render_thread_last_frame();
    return frame ? frame | RENDER_FRAME_TOKEN : 0;
}

unsigned gpu_timing_resolve_input_frame(unsigned frame)
{
    return frame & RENDER_FRAME_TOKEN ? render_thread_frame_swap(frame & ~RENDER_FRAME_TOKEN) : frame;
}

static uint64_t swap_start(unsigned index)
{
    return index < FRAME_CAPACITY ? frames[index].started : late_swaps[index - FRAME_CAPACITY].started;
}

static uint64_t swap_submission(unsigned index)
{
    return index < FRAME_CAPACITY ? frames[index].submitted : late_swaps[index - FRAME_CAPACITY].submitted;
}

bool gpu_timing_capture_active_enabled(void)
{
    return active_capture;
}

static bool same_display_buffer(const SceDisplayFrameBuf *a, const SceDisplayFrameBuf *b)
{
    return a->base == b->base && a->pitch == b->pitch && a->pixelformat == b->pixelformat
        && a->width == b->width && a->height == b->height;
}

void gpu_timing_capture_active(FILE *log, unsigned render_frame, unsigned image)
{
    if (!active_capture || !image) return;
    const unsigned swap = gpu_timing_input_frame();
    if (!render_frame || !swap || sceKernelGetThreadId() != graphics_thread) {
        fprintf(log, "gpu_active_capture status=untracked image=%u render=%u swap=%u\n", image, render_frame, swap);
        return;
    }
    sceGxmDisplayQueueFinish();
    const unsigned callbacks = atomic_load_explicit(&display_count, memory_order_acquire);
    const unsigned i = swap - 1;
    if (callbacks != swap || atomic_load_explicit(&display_dropped, memory_order_relaxed)
        || !swap_submission(i) || display_frames[i].queued < swap_start(i)
        || !display_frames[i].framebuffer || (uintptr_t)capture_callback_frame.base != display_frames[i].framebuffer) {
        fprintf(log, "gpu_active_capture status=callback_mismatch image=%u render=%u swap=%u callbacks=%u\n",
            image, render_frame, swap, callbacks);
        return;
    }
    const SceDisplayFrameBuf expected = capture_callback_frame;
    enum { MAX_CAPTURE_WIDTH = 960, MAX_CAPTURE_HEIGHT = 544, MAX_CAPTURE_PITCH = 2048, WAIT_BLANKS = 3 };
    if (expected.pixelformat != SCE_DISPLAY_PIXELFORMAT_A8B8G8R8 || !expected.width || !expected.height
        || expected.width > MAX_CAPTURE_WIDTH || expected.height > MAX_CAPTURE_HEIGHT
        || expected.pitch < expected.width || expected.pitch > MAX_CAPTURE_PITCH) {
        fprintf(log, "gpu_active_capture status=layout image=%u render=%u swap=%u format=%08" PRIx32
            " pitch=%u width=%u height=%u\n", image, render_frame, swap, (uint32_t)expected.pixelformat,
            (unsigned)expected.pitch, (unsigned)expected.width, (unsigned)expected.height);
        return;
    }

    SceDisplayFrameBuf active = {.size = sizeof(active)};
    int32_t blank;
    unsigned waits = 0;
    for (;;) {
        blank = sceDisplayGetVcount();
        const int result = sceDisplayGetFrameBuf(&active, SCE_DISPLAY_SETBUF_IMMEDIATE);
        if (result >= 0 && blank >= display_frames[i].vcount && blank == sceDisplayGetVcount()
            && same_display_buffer(&active, &expected)) break;
        if (waits == WAIT_BLANKS || sceDisplayWaitVblankStartMulti(1) < 0) {
            fprintf(log, "gpu_active_capture status=not_active image=%u render=%u swap=%u callbacks=%u"
                " callback=%08" PRIx32 " active=%08" PRIx32 " vblank=%" PRId32 " waits=%u result=%d\n",
                image, render_frame, swap, callbacks, (uint32_t)(uintptr_t)expected.base,
                (uint32_t)(uintptr_t)active.base, blank, waits, result);
            return;
        }
        ++waits;
    }

    const unsigned width = active.width, height = active.height;
    const size_t bytes = (size_t)width * height * 3;
    uint8_t *rgb = malloc(bytes);
    if (!rgb) {
        fprintf(log, "gpu_active_capture status=allocation image=%u render=%u swap=%u\n", image, render_frame, swap);
        return;
    }
    uint32_t hash = UINT32_C(2166136261);
    uint8_t *out = rgb;
    for (unsigned y = 0; y < height; ++y) {
        const uint8_t *pixel = (const uint8_t *)active.base + (size_t)y * active.pitch * 4;
        for (unsigned x = 0; x < width; ++x, pixel += 4) {
            for (unsigned channel = 0; channel < 3; ++channel) {
                const uint8_t value = pixel[channel];
                *out++ = value;
                hash = (hash ^ value) * UINT32_C(16777619);
            }
        }
    }
    SceDisplayFrameBuf after = {.size = sizeof(after)};
    if (sceDisplayGetFrameBuf(&after, SCE_DISPLAY_SETBUF_IMMEDIATE) < 0 || !same_display_buffer(&active, &after)) {
        free(rgb);
        fprintf(log, "gpu_active_capture status=activation_changed image=%u render=%u swap=%u\n", image, render_frame, swap);
        return;
    }
    fprintf(log, "gpu_active_capture status=verified image=%u render=%u swap=%u callbacks=%u"
        " callback=%08" PRIx32 " active=%08" PRIx32 " callback_vblank=%" PRId32 " vblank=%" PRId32
        " last_vblank=%" PRId32 " waits=%u sync=%u format=%08" PRIx32 " pitch=%u width=%u height=%u hash=%08" PRIx32 "\n",
        image, render_frame, swap, callbacks, (uint32_t)(uintptr_t)expected.base, (uint32_t)(uintptr_t)active.base,
        display_frames[i].vcount, blank, sceDisplayGetVcount(), waits, (unsigned)display_sync[i],
        (uint32_t)active.pixelformat, (unsigned)active.pitch, width, height, hash);

    static uint64_t session;
    if (!session) session = sceKernelGetSystemTimeWide();
    char name[64], path[128];
    snprintf(name, sizeof(name), "racer-active-%" PRIu64 "-%04u.ppm", session, image);
    snprintf(path, sizeof(path), "uma0:/Transfer/SW_RACER/%s", name);
    FILE *file = fopen(path, "wb");
    if (!file) {
        snprintf(path, sizeof(path), "ux0:/data/%s", name);
        file = fopen(path, "wb");
    }
    bool saved = false;
    if (file) {
        saved = fprintf(file, "P6\n%u %u\n255\n", width, height) > 0 && fwrite(rgb, 1, bytes, file) == bytes;
        saved = fclose(file) == 0 && saved;
        if (!saved) sceIoRemove(path);
    }
    free(rgb);
    if (saved) fprintf(log, "gpu_capture=saved path=%s\n", path);
    else fprintf(log, "gpu_active_capture status=write_error image=%u render=%u swap=%u\n", image, render_frame, swap);
}

bool gpu_timing_input_scanout(unsigned frame, uint64_t *at_us, int32_t *vcount)
{
    frame = gpu_timing_resolve_input_frame(frame);
    const unsigned count = atomic_load_explicit(&display_count, memory_order_acquire);
    const unsigned finished = atomic_load_explicit(&finished_swaps, memory_order_acquire);
    if (!frame || frame > count || frame > finished) return false;
    const unsigned at = frame - 1;
    const uint64_t shown = display_frames[at].queued;
    if (!swap_submission(at) || shown < swap_start(at)
        || (frame < finished && shown >= swap_start(frame))
        || (at && display_frames[at - 1].vcount == display_frames[at].vcount)) return false;
    *at_us = shown;
    *vcount = display_frames[at].vcount;
    return true;
}

void gpu_timing_jit_load(FILE *log, unsigned load)
{
    if (!jit_race_trace) return;
    jit_load = (JitRaceFrame){unicorn_vita_profile, sceKernelGetSystemTimeWide()};
    fprintf(log, "jit_race_load load=%u at_us=%" PRIu64 " capacity=%" PRIu32
        " flush_total=%" PRIu32 " full_total=%" PRIu32 " translate_total=%" PRIu32 "\n",
        load, jit_load.at, jit_load.totals.cache_bytes, jit_load.totals.cache_flushes,
        jit_load.totals.cache_full, jit_load.totals.translate.calls);
}

static void report_jit_frame(FILE *log, unsigned load, unsigned index, unsigned token, unsigned swap)
{
    const JitRaceFrame *frame = &jit_frames[index];
    const JitRaceFrame *previous = index ? &jit_frames[index - 1] : &jit_load;
    const UnicornVitaProfile *now = &frame->totals, *before = &previous->totals;
    fprintf(log, "jit_race_frame load=%u racing_frame=%u display_frame=%u render_frame=%u"
        " begin_us=%" PRIu64 " end_us=%" PRIu64 " capacity=%" PRIu32 " flushes=%" PRIu32
        " full=%" PRIu32 " epoch=%" PRIu32 " translate_calls=%" PRIu32 " translate_samples=%" PRIu32
        " translate_sample_us=%" PRIu64 " exact_translate_us=%" PRIu64 " exact_flush_us=%" PRIu64
        " sync_calls=%" PRIu32 " sync_samples=%" PRIu32 " sync_sample_us=%" PRIu64 "\n",
        load, index + 1, swap, token & ~RENDER_FRAME_TOKEN, previous->at, frame->at, now->cache_bytes,
        now->cache_flushes - before->cache_flushes, now->cache_full - before->cache_full, now->cache_flushes,
        now->translate.calls - before->translate.calls, now->translate.samples - before->translate.samples,
        now->translate.sample_us - before->translate.sample_us, now->exact_translate_us - before->exact_translate_us,
        now->exact_flush_us - before->exact_flush_us, now->sync_domain.calls - before->sync_domain.calls,
        now->sync_domain.samples - before->sync_domain.samples, now->sync_domain.sample_us - before->sync_domain.sample_us);
    if (token & RENDER_FRAME_TOKEN) render_thread_report_jit_frame(log, token & ~RENDER_FRAME_TOKEN, swap);
}

static void report_display_activation(FILE *log)
{
    if (!activation_requested || activation_reported) return;
    activation_reported = true;
    atomic_store_explicit(&activation_recording, false, memory_order_release);
    const unsigned samples = atomic_load_explicit(&activation_count, memory_order_acquire);
    const unsigned flips = atomic_load_explicit(&display_count, memory_order_acquire);
    const int32_t last = samples ? display_activation[samples - 1].vcount : -1;
    unsigned submitted = 0;
    for (unsigned i = activation_first_flip; i < flips && display_frames[i].vcount <= last; ++i) {
        const unsigned probe_index = i - activation_first_flip;
        const bool observed_begin = probe_index < DISPLAY_ACTIVATION_CAPACITY
            && activation_submit[probe_index].before_us;
        fprintf(log, "display_probe_submit index=%u at_us=%" PRIu64 " vcount=%" PRId32
            " buffer=0x%08" PRIx32 " sync=%u before_us=%" PRIu64 " before_vcount=%" PRId32 "\n",
            i + 1, display_frames[i].queued, display_frames[i].vcount,
            (uint32_t)display_frames[i].framebuffer, display_sync[i],
            observed_begin ? activation_submit[probe_index].before_us : 0,
            observed_begin ? activation_submit[probe_index].before_vcount : -1);
        ++submitted;
    }
    for (unsigned i = 0; i < samples; ++i) {
        const DisplayActivation *row = &display_activation[i];
        fprintf(log, "display_probe_current at_us=%" PRIu64 " vcount=%" PRId32
            " buffer=0x%08" PRIx32 " result=%" PRId32 "\n", row->at, row->vcount, (uint32_t)row->buffer, row->result);
    }
    fprintf(log, "display_probe_end submissions=%u observations=%u capacity=%u\n",
        submitted, samples, DISPLAY_ACTIVATION_CAPACITY);
}

void gpu_timing_visible_race(FILE *log, unsigned load, unsigned frame)
{
    enum { FLUSH_FRAME = VISIBLE_RACE_WINDOW + 4 };
    static unsigned ids[VISIBLE_RACE_WINDOW], current_load;
    if (!visible_race_trace || worker < 0 || !frame) return;
    if (activation_requested && !activation_reported && frame == 1 && load >= 2
        && !atomic_load_explicit(&activation_recording, memory_order_relaxed)) {
        activation_first_flip = atomic_load_explicit(&display_count, memory_order_acquire);
        atomic_store_explicit(&activation_recording, true, memory_order_release);
    }
    if (current_load != load || frame == 1) {
        current_load = load;
        memset(ids, 0, sizeof(ids));
        if (jit_race_trace) memset(jit_frames, 0, sizeof(jit_frames));
    }
    if (frame <= VISIBLE_RACE_WINDOW) {
        ids[frame - 1] = gpu_timing_game_frame();
        if (jit_race_trace) jit_frames[frame - 1] = (JitRaceFrame){unicorn_vita_profile, sceKernelGetSystemTimeWide()};
    }
    if (frame != FLUSH_FRAME) return;

    unsigned matched = 0;
    for (unsigned i = 0; i < VISIBLE_RACE_WINDOW; ++i) {
        if (jit_race_trace && jit_frames[i].at) report_jit_frame(log, load, i, ids[i], gpu_timing_resolve_input_frame(ids[i]));
        uint64_t shown;
        int32_t blank;
        if (!gpu_timing_input_scanout(ids[i], &shown, &blank)) continue;
        fprintf(log, "visible_race_scanout load=%u racing_frame=%u display_frame=%u vcount=%" PRId32 " at_us=%" PRIu64 "\n",
            load, i + 1, gpu_timing_resolve_input_frame(ids[i]), blank, shown);
        ++matched;
    }
    fprintf(log, "visible_race_scanout_end load=%u matched=%u expected=%u\n", load, matched, VISIBLE_RACE_WINDOW);
    if (load >= 2) report_display_activation(log);
    fflush(log);
}

uint32_t gpu_timing_last_fragment(void)
{
    return last_fragment;
}

uint32_t gpu_timing_completed_fragment(void)
{
    return query_fence.address ? *query_fence.address : 0;
}

static uint32_t completed(void)
{
    return *notification;
}

static void sample_active_buffer(void)
{
    if (!atomic_load_explicit(&activation_recording, memory_order_acquire)) return;
    const unsigned count = atomic_load_explicit(&activation_count, memory_order_relaxed);
    if (count == DISPLAY_ACTIVATION_CAPACITY) return;
    const int32_t blank = sceDisplayGetVcount();
    SceDisplayFrameBuf frame = {.size = sizeof(frame)};
    const int32_t result = sceDisplayGetFrameBuf(&frame, SCE_DISPLAY_SETBUF_IMMEDIATE);
    const uint64_t observed = sceKernelGetSystemTimeWide();
    if (blank != sceDisplayGetVcount()) return;
    const uintptr_t buffer = (uintptr_t)frame.base;
    if (count) {
        const DisplayActivation *previous = &display_activation[count - 1];
        if (previous->vcount == blank && previous->buffer == buffer && previous->result == result) return;
    }
    display_activation[count] = (DisplayActivation){observed, buffer, blank, result};
    atomic_store_explicit(&activation_count, count + 1, memory_order_release);
}

static int sample_gpu(SceSize size, void *argument)
{
    (void)size;
    (void)argument;
    uint32_t previous = 0;
    while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
        const uint32_t fence = completed();
        if (fence != previous) {
            previous = fence;
            if (spans < NOTIFICATION_CAPACITY)
                observations[spans++] = (Observation){sceKernelGetSystemTimeWide(), fence};
            else
                ++dropped_observations;
        }
        if (activation_requested) sample_active_buffer();
        sceKernelDelayThread(500);
    }
    return 0;
}

bool gpu_timing_configure(FILE *log)
{
    static const char path[] = "ux0:/data/SW_RACER/gpu-timing.txt";
    active_capture = sceIoRemove("ux0:/data/SW_RACER/race-capture-active-display.txt") >= 0;
    if (active_capture) fputs("gpu_active_capture=enabled\n", log);
    FILE *marker = fopen(path, "rb");
    if (!marker) {
        requested = active_capture;
        return true;
    }
    char option[16];
    const bool complete = fgets(option, sizeof(option), marker) && fgetc(marker) == EOF;
    fclose(marker);
    if (sceIoRemove(path) < 0 || !complete || (strcmp(option, "default\n") && strcmp(option, "no-wait\n"))) {
        fputs("gpu_timing_error=invalid_request\n", log);
        return false;
    }
    requested = true;
    no_vblank = !strcmp(option, "no-wait\n");
    memory_every_swap = sceIoRemove("ux0:/data/SW_RACER/gpu-memory-every-picture.txt") >= 0;
    fprintf(log, "gpu_memory_query=%s\n", memory_every_swap ? "every_swap" : "stage_samples");
    visible_race_trace = sceIoRemove("ux0:/data/SW_RACER/visible-scanout.txt") >= 0;
    activation_requested = sceIoRemove("ux0:/data/SW_RACER/display-activation.txt") >= 0;
    if (activation_requested) {
        visible_race_trace = true;
        fputs("display_probe=active_buffer_at_vblank\n", log);
    }
    static const char jit_path[] = "ux0:/data/SW_RACER/race-jit-frames.txt";
    FILE *jit_marker = fopen(jit_path, "rb");
    if (jit_marker) {
        char mode[12];
        const bool valid = fgets(mode, sizeof(mode), jit_marker) && fgetc(jit_marker) == EOF;
        fclose(jit_marker);
        if (sceIoRemove(jit_path) < 0 || !valid || (strcmp(mode, "sample\n") && strcmp(mode, "exact\n"))) {
            fputs("jit_race_error=invalid_request\n", log);
            return false;
        }
        jit_race_trace = visible_race_trace = true;
        unicorn_vita_exact_jit = !strcmp(mode, "exact\n");
        fprintf(log, "jit_race_mode=%s\n", unicorn_vita_exact_jit ? "exact" : "sample");
    }
    return true;
}

bool gpu_timing_no_vblank(void)
{
    return no_vblank;
}

void gpu_timing_start(FILE *log)
{
    if (!requested) return;
    const unsigned int initial = vsync_interval;
    if (no_vblank) vglWaitVblankStart(GL_FALSE);
    fprintf(log, "gpu_vblank initial=%u effective=%u\n", initial, vsync_interval);
    graphics_thread = sceKernelGetThreadId();
    atomic_store_explicit(&display_recording, true, memory_order_release);
    notification = query_fence.address;
    if (!notification) {
        fputs("gpu_timing=notification_unavailable\n", log);
        return;
    }
    worker = sceKernelCreateThread("RacerGpuTiming", sample_gpu, 0x10000108, 4096, 0, 0x00080000, NULL);
    const int result = worker < 0 ? worker : sceKernelStartThread(worker, 0, NULL);
    if (result < 0) {
        if (worker >= 0) sceKernelDeleteThread(worker);
        worker = -1;
    }
    fprintf(log, "gpu_timing=fragment_notification poll_us=500 worker=%d\n", result);
}

void gpu_timing_swap_begin(void)
{
    if (worker < 0) return;
    if (swaps == DISPLAY_CAPACITY) {
        last_queued_swap = 0;
        return;
    }
    FrameTiming *sample = swaps < FRAME_CAPACITY ? &frames[swaps] : &overflow_swap;
    ++swaps;
    if (sample == &overflow_swap) *sample = (FrameTiming){0};
    sample->completed_before = completed();
    sample->started = sceKernelGetSystemTimeWide();
    atomic_store_explicit(&swapping, sample, memory_order_release);
}

bool gpu_timing_memory_every_swap(void)
{
    return memory_every_swap;
}

void gpu_timing_note_memory(uint32_t vram, uint32_t ram)
{
    memory_vram = vram;
    memory_ram = ram;
}

void gpu_timing_swap_end(void)
{
    FrameTiming *sample = atomic_exchange_explicit(&swapping, NULL, memory_order_acq_rel);
    if (!sample) return;
    if (sample->queue_calls == 1) last_queued_swap = swaps;
    if (sample == &overflow_swap) {
        late_swaps[swaps - FRAME_CAPACITY - 1].started = sample->started;
        late_swaps[swaps - FRAME_CAPACITY - 1].submitted = sample->submitted;
        late_swaps[swaps - FRAME_CAPACITY - 1].fence = sample->fence;
    } else {
        sample->ended = sceKernelGetSystemTimeWide();
        sample->completed_after = completed();
        if (memory_every_swap) gpu_timing_note_memory(vglMemTotal(VGL_MEM_VRAM) - vglMemFree(VGL_MEM_VRAM),
            vglMemTotal(VGL_MEM_RAM) - vglMemFree(VGL_MEM_RAM));
        sample->used_vram = memory_vram;
        sample->used_ram = memory_ram;
    }
    atomic_store_explicit(&finished_swaps, swaps, memory_order_release);
}

static FrameTiming *game_swap(void)
{
    FrameTiming *sample = atomic_load_explicit(&swapping, memory_order_acquire);
    return sample && sceKernelGetThreadId() == graphics_thread ? sample : NULL;
}

int __real_sceGxmEndScene(SceGxmContext *, const SceGxmNotification *, const SceGxmNotification *);
int __wrap_sceGxmEndScene(SceGxmContext *context, const SceGxmNotification *vertex, const SceGxmNotification *fragment)
{
    FrameTiming *sample = game_swap();
    const uint64_t began = sample ? sceKernelGetSystemTimeWide() : 0;
    const int result = __real_sceGxmEndScene(context, vertex, fragment);
    if (result >= 0 && fragment && fragment->address == query_fence.address) last_fragment = fragment->value;
    if (!sample) return result;
    sample->end_scene_us += sceKernelGetSystemTimeWide() - began;
    ++sample->end_scene_calls;
    if (result >= 0 && fragment && fragment->address == notification) {
        sample->fence = fragment->value;
        sample->submitted = began;
    }
    return result;
}

int __real_sceGxmDisplayQueueAddEntry(SceGxmSyncObject *, SceGxmSyncObject *, const void *);
int __wrap_sceGxmDisplayQueueAddEntry(SceGxmSyncObject *old, SceGxmSyncObject *next, const void *callback)
{
    FrameTiming *sample = game_swap();
    if (!sample) return __real_sceGxmDisplayQueueAddEntry(old, next, callback);
    const uint64_t began = sceKernelGetSystemTimeWide();
    const int result = __real_sceGxmDisplayQueueAddEntry(old, next, callback);
    sample->queue_us += sceKernelGetSystemTimeWide() - began;
    ++sample->queue_calls;
    return result;
}

int __real_sceDisplayWaitVblankStartMulti(unsigned int);
int __wrap_sceDisplayWaitVblankStartMulti(unsigned int count)
{
    FrameTiming *sample = game_swap();
    if (!sample) return __real_sceDisplayWaitVblankStartMulti(count);
    const uint64_t began = sceKernelGetSystemTimeWide();
    const int result = __real_sceDisplayWaitVblankStartMulti(count);
    sample->vblank_us += sceKernelGetSystemTimeWide() - began;
    ++sample->vblank_calls;
    return result;
}

int __real_sceKernelWaitSema(SceUID, int, unsigned int *);
int __wrap_sceKernelWaitSema(SceUID sem, int count, unsigned int *timeout)
{
    FrameTiming *sample = game_swap();
    if (!sample) return __real_sceKernelWaitSema(sem, count, timeout);
    const uint64_t began = sceKernelGetSystemTimeWide();
    const int result = __real_sceKernelWaitSema(sem, count, timeout);
    sample->gpu_buffer_wait_us += sceKernelGetSystemTimeWide() - began;
    ++sample->buffer_wait_calls;
    return result;
}

int __real_sceDisplaySetFrameBuf(const SceDisplayFrameBuf *, SceDisplaySetBufSync);
int __wrap_sceDisplaySetFrameBuf(const SceDisplayFrameBuf *frame, SceDisplaySetBufSync sync)
{
    const bool probing = activation_requested
        && atomic_load_explicit(&activation_recording, memory_order_acquire);
    const int32_t before_vcount = probing ? sceDisplayGetVcount() : -1;
    const uint64_t before_us = probing ? sceKernelGetSystemTimeWide() : 0;
    const int result = __real_sceDisplaySetFrameBuf(frame, sync);
    if (result >= 0 && frame && frame->base && atomic_load_explicit(&display_recording, memory_order_acquire)) {
        // VitaGL's display callback is serial and runs only once per queued buffer.
        const unsigned i = atomic_load_explicit(&display_count, memory_order_relaxed);
        if (i < DISPLAY_CAPACITY) {
            display_frames[i].queued = sceKernelGetSystemTimeWide();
            display_frames[i].vcount = sceDisplayGetVcount();
            display_frames[i].framebuffer = (uintptr_t)frame->base;
            display_sync[i] = (uint8_t)sync;
            if (active_capture) capture_callback_frame = *frame;
            if (probing && i - activation_first_flip < DISPLAY_ACTIVATION_CAPACITY) {
                activation_submit[i - activation_first_flip].before_us = before_us;
                activation_submit[i - activation_first_flip].before_vcount = before_vcount;
            }
            atomic_store_explicit(&display_count, i + 1, memory_order_release);
        } else {
            atomic_fetch_add_explicit(&display_dropped, 1, memory_order_relaxed);
        }
    }
    return result;
}

void gpu_timing_report(FILE *log)
{
    if (atomic_load_explicit(&display_recording, memory_order_relaxed)) {
        sceGxmDisplayQueueFinish();
        atomic_store_explicit(&display_recording, false, memory_order_release);
        const unsigned displayed = atomic_load_explicit(&display_count, memory_order_acquire);
        fprintf(log, "display_timing_totals captured=%u dropped=%u capacity=%u\n", displayed,
            atomic_load_explicit(&display_dropped, memory_order_relaxed), DISPLAY_CAPACITY);
        for (unsigned i = 0; i < displayed; ++i) {
            fprintf(log, "display_flip=%u at_us=%" PRIu64 " vcount=%" PRId32 " buffer=0x%08" PRIx32 " sync=%u\n",
                i + 1, display_frames[i].queued, display_frames[i].vcount,
                (uint32_t)display_frames[i].framebuffer, display_sync[i]);
        }
    }
    if (worker < 0) return;
    atomic_store_explicit(&stop, true, memory_order_relaxed);
    sceKernelWaitThreadEnd(worker, NULL, NULL);
    sceKernelDeleteThread(worker);
    worker = -1;
    unsigned position = 0;
    const bool compact = race_report_compact();
    const unsigned detailed = swaps < FRAME_CAPACITY ? swaps : FRAME_CAPACITY;
    for (unsigned i = 0; i < detailed; ++i) {
        const FrameTiming *frame = &frames[i];
        while (position < spans && (frame->fence > observations[position].fence
                || frame->submitted > observations[position].observed)) ++position;
        const uint64_t observed = frame->submitted && position < spans ? observations[position].observed : 0;
        if (compact) {
            fprintf(log, "gpu_swap=%u at_us=%" PRIu64 " submitted_us=%" PRIu64 " observed_us=%" PRIu64 "\n",
                i + 1, frame->started, frame->submitted, observed);
            continue;
        }
        fprintf(log, "gpu_swap=%u at_us=%" PRIu64 " swap_us=%" PRIu64 " end_scene_calls=%u end_scene_us=%" PRIu64
            " queue_calls=%u queue_us=%" PRIu64 " vblank_calls=%u vblank_us=%" PRIu64
            " buffer_wait_calls=%u buffer_wait_us=%" PRIu64 " fence=%u completed_before=%u completed_after=%u"
            " submitted_us=%" PRIu64 " observed_us=%" PRIu64 " vram_used=%" PRIu32 " ram_used=%" PRIu32 "\n",
            i + 1, frame->started, frame->ended - frame->started, frame->end_scene_calls, frame->end_scene_us,
            frame->queue_calls, frame->queue_us, frame->vblank_calls, frame->vblank_us,
            frame->buffer_wait_calls, frame->gpu_buffer_wait_us, frame->fence, frame->completed_before,
            frame->completed_after, frame->submitted, observed, frame->used_vram, frame->used_ram);
    }
    unsigned late_missing = 0;
    for (unsigned i = detailed; i < swaps; ++i) {
        const uint32_t fence = late_swaps[i - FRAME_CAPACITY].fence;
        const uint64_t submitted = swap_submission(i);
        while (position < spans && (fence > observations[position].fence
                || submitted > observations[position].observed)) ++position;
        const uint64_t observed = submitted && position < spans ? observations[position].observed : 0;
        late_missing += observed == 0;
        fprintf(log, "gpu_swap=%u at_us=%" PRIu64 " submitted_us=%" PRIu64 " observed_us=%" PRIu64 "\n",
            i + 1, swap_start(i), submitted, observed);
    }
    fprintf(log, "gpu_timing_late missing=%u\n", late_missing);
    fprintf(log, "gpu_timing_summary frames=%u observations=%u dropped=%u\n", swaps, spans, dropped_observations);
    fprintf(log, "gpu_timing_detail frames=%u swap_markers=%u\n", detailed, swaps);
}
