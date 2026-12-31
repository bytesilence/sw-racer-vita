#include "win32_audio.h"
#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
#include "race_tick.h"
#endif
#include "thread_load.h"
#include "vita_audio.h"

#include <inttypes.h>
#include <math.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/x86.h>

enum { DEVICE, LISTENER, SOURCE, INTERFACES, SLOTS = 80, STRIDE = 8, PAGE = 4096,
    OBJECTS = WIN32_AUDIO_THUNKS + PAGE, OBJECT_STRIDE = 4,
    DEVICE_OBJECT = OBJECTS + 0x400, LISTENER_OBJECT = DEVICE_OBJECT + OBJECT_STRIDE,
    SOURCE_OBJECTS = LISTENER_OBJECT + OBJECT_STRIDE,
    SCRATCH = 0x71000000, SCRATCH_BYTES = 1024 * 1024,
    EVENT_HANDLE = 0x74330000, EVENT_LIMIT = 8, THREAD_HANDLE = 0x74330100,
    OK = 0, E_FAIL = 0x80004005u, E_ARGUMENT = 0x80070057u, E_INTERFACE = 0x80004002u,
    E_UNIMPLEMENTED = 0x80004001u, E_NO_MEMORY = 0x8007000eu };

// The original PE calls the A3D device, listener and source vtables via stdcall.
// Counts include the receiver. Reserved slots return failure with the correct stack size.
static const uint8_t method_args[INTERFACES][SLOTS] = {
    [DEVICE] = {3,1,1,4,4,2,2,2,2,2,2,2,1,1,3,4,2,3,3,3,2,2,2,2,2,2,2,2,2,2,2,1,2,2,2,2,2,2,2,2,1,2},
    [LISTENER] = {3,1,1,4,4,2,2,4,4,2,2,7,7,2,2,4,4,2,2},
    [SOURCE] = {3,1,1,2,3,2,1,2,2,1,2,8,5,2,1,1,2,2,2,2,4,4,2,2,4,4,2,2,7,7,2,2,4,4,2,2,4,4,
                4,4,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,3,3,3,1,2,2,2,2,2,2},
};
_Static_assert(INTERFACES * SLOTS * STRIDE <= PAGE,
    "audio thunk reservation");
_Static_assert(SOURCE_OBJECTS + VITA_AUDIO_VOICES * OBJECT_STRIDE <= OBJECTS + PAGE, "audio object reservation");

static const uint8_t a3d_class[16] = {0x24,0x2c,0xfa,0x92,0x3c,0x25,0xd2,0x11,0x90,0xfb,0,0x60,8,0xa1,0xf4,0x41};
static const uint8_t a3d_iid[16] = {0x80,2,0xc4,0xe4,0xba,0xcc,0xd2,0x11,0x9d,0xcf,0,0x50,4,0x11,0x58,0x2f};
static uint8_t listener_iid[16];
static FILE *report;
static unsigned events, unsupported_count, play_count, loop_count, stream_count, stream_refills, allocations;
static bool tried_music_binding;
static uint32_t device_refs, listener_refs;
static bool device_active;
static struct { VitaAudioVoice *voice; uint32_t start, first, second; } lock_region;

enum { VOICE_JOBS = 16 };  // 11.03: effects as well (crashes come in bursts); a full queue falls back to the race thread
enum { VOICE_SLOW_US = 100000 };
typedef struct {
    VitaAudioBuffer *buffer;
    uint32_t offset;
    uint64_t queued_at;
    bool measure;
    char path[WIN32_NATIVE_PATH_SIZE];
} VoiceJob;

static struct {
    VoiceJob jobs[VOICE_JOBS];
    unsigned head, count;
    atomic_uint submitted, ready, failed, max_us, last_hash, observed_cores;
    bool stop;
} voice_loader;
static SceUID voice_thread = -1, voice_wake = -1;
static uint32_t voice_affinity;

static bool write_word(uc_engine *uc, uint32_t address, uint32_t word)
{
    return address && uc_mem_write(uc, address, &word, sizeof(word)) == UC_ERR_OK;
}

static float as_float(uint32_t word)
{
    float value;
    memcpy(&value, &word, sizeof(value));
    return value;
}

static bool write_float(uc_engine *uc, uint32_t address, float value)
{
    return address && uc_mem_write(uc, address, &value, sizeof(value)) == UC_ERR_OK;
}

static float clip(float x, float lower, float upper)
{
    return !(x >= lower) ? lower : x > upper ? upper : x;
}

static VitaAudioVoice *voice_at(uint32_t object)
{
    const uint32_t offset = object - SOURCE_OBJECTS;
    if (offset % OBJECT_STRIDE || offset / OBJECT_STRIDE >= VITA_AUDIO_VOICES) return NULL;
    VitaAudioVoice *voice = &vita_audio_voices[offset / OBJECT_STRIDE];
    return voice->refs ? voice : NULL;
}

static VitaAudioVoice *new_voice(uc_engine *uc, uint32_t output)
{
    for (unsigned i = 0; i < VITA_AUDIO_VOICES; ++i) {
        VitaAudioVoice *voice = &vita_audio_voices[i];
        if (!voice->refs) {
            if (!write_word(uc, output, SOURCE_OBJECTS + i * OBJECT_STRIDE)) return NULL;
            *voice = (VitaAudioVoice){.refs = 1, .pitch = 1, .gain = 1, .pan_left = 1, .pan_right = 1,
                .distance_scale = 1, .min_distance = 1, .max_distance = 10000};
            return voice;
        }
    }
    return NULL;
}

static void set_step(VitaAudioVoice *voice)
{
    voice->step = (uint32_t)((65536.0f / VITA_AUDIO_RATE) * voice->rate * voice->pitch);
}

static uint32_t wave_pcm_hash(const VitaAudioBuffer *buffer)
{
    const uint8_t *pcm = (const uint8_t *)buffer->samples;
    uint32_t hash = UINT32_C(2166136261);
    for (uint32_t i = 0; i < buffer->bytes; ++i) hash = (hash ^ pcm[i]) * UINT32_C(16777619);
    return hash;
}

static int voice_worker(SceSize args, void *data)
{
    Win32Files *prefill = args == sizeof(Win32Files *) ? *(Win32Files **)data : NULL;
    for (;;) {
        if (prefill) {
            if (sceKernelPollSema(voice_wake, 1) < 0) {
                if (win32_files_prefill_race_sfx(prefill)) continue;
                prefill = NULL;
                if (sceKernelWaitSema(voice_wake, 1, NULL) < 0) break;
            }
        } else if (sceKernelWaitSema(voice_wake, 1, NULL) < 0) break;
        vita_audio_lock();
        if (voice_loader.stop) {
            vita_audio_unlock();
            break;
        }
        const VoiceJob job = voice_loader.jobs[voice_loader.head];
        voice_loader.head = (voice_loader.head + 1) % VOICE_JOBS;
        --voice_loader.count;
        vita_audio_unlock();

        SceKernelThreadInfo info = {.size = sizeof(info)};
        if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0 && (unsigned)info.currentCpuId < 4) {
            atomic_fetch_or_explicit(&voice_loader.observed_cores, 1u << info.currentCpuId, memory_order_relaxed);
        }
        VitaAudioBuffer *buffer = job.buffer;
        const uint64_t opening = sceKernelGetProcessTimeWide();
        const SceUID fd = sceIoOpen(job.path, SCE_O_RDONLY, 0);
        const unsigned open_us = (unsigned)(sceKernelGetProcessTimeWide() - opening);
        uint32_t done = 0;
        if (fd >= 0) {
            while (done < buffer->bytes) {
                const int read = sceIoPread(fd, (uint8_t *)buffer->samples + done, buffer->bytes - done,
                    (SceOff)job.offset + done);
                if (read <= 0) break;
                done += read;
            }
            sceIoClose(fd);
        }
        const bool loaded = done == buffer->bytes;
        const uint32_t hash = job.measure && loaded ? wave_pcm_hash(buffer) : 0;
        const unsigned elapsed = (unsigned)(sceKernelGetProcessTimeWide() - job.queued_at);
        vita_audio_lock();
        buffer->failed = !loaded;
        buffer->pending = false;
        buffer->async_unmixed = loaded;
        if (buffer->failed) {
            ++voice_loader.failed;
        } else {
            voice_loader.last_hash = hash;
            ++voice_loader.ready;
            if (elapsed > voice_loader.max_us) voice_loader.max_us = elapsed;
        }
        vita_audio_drop_buffer(buffer);
        vita_audio_unlock();
        vita_audio_wake();
        // 11.90: from the queue to the last byte, and the opening alone.
        if (elapsed > VOICE_SLOW_US)
            fprintf(report, "voice_load_slow us=%u open_us=%u loaded=%u path=%s\n", elapsed, open_us, loaded, job.path);
    }
    return 0;
}

void win32_audio_start_voice_worker(FILE *log, Win32Files *files)
{
    voice_wake = sceKernelCreateSema("RacerVoiceJobs", 0, 0, VOICE_JOBS, NULL);
    if (voice_wake < 0) return;
    voice_thread = sceKernelCreateThread("RacerVoiceLoader", voice_worker, 0x10000108, 0x6000, 0,
        SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT, NULL);
    thread_load_note("RacerVoiceLoader", voice_thread);
    const int status = voice_thread < 0 ? voice_thread : sceKernelStartThread(voice_thread, sizeof(files), &files);
    if (status < 0) {
        if (voice_thread >= 0) sceKernelDeleteThread(voice_thread);
        sceKernelDeleteSema(voice_wake);
        voice_thread = voice_wake = -1;
    }
    SceKernelThreadInfo info = {.size = sizeof(info)};
    if (status >= 0 && sceKernelGetThreadInfo(voice_thread, &info) >= 0) voice_affinity = info.currentCpuAffinityMask;
    fprintf(log, "voice_worker_status=%d thread=%d affinity=0x%08" PRIx32 "\n", status, voice_thread, voice_affinity);
}

void win32_audio_stop_voice_worker(void)
{
    if (voice_thread < 0) return;
    vita_audio_lock();
    voice_loader.stop = true;
    vita_audio_unlock();
    sceKernelSignalSema(voice_wake, 1);
    sceKernelWaitThreadEnd(voice_thread, NULL, NULL);
    sceKernelDeleteThread(voice_thread);
    sceKernelDeleteSema(voice_wake);
    voice_thread = voice_wake = -1;

    vita_audio_lock();
    for (unsigned i = 0; i < voice_loader.count; ++i) {
        VitaAudioBuffer *buffer = voice_loader.jobs[(voice_loader.head + i) % VOICE_JOBS].buffer;
        buffer->pending = false;
        buffer->failed = true;
        vita_audio_drop_buffer(buffer);
    }
    voice_loader.count = 0;
    vita_audio_unlock();
}

bool win32_audio_queue_voice(uint32_t source, const char *path, uint32_t offset, uint32_t size, bool measure)
{
    if (voice_thread < 0) return false;
    vita_audio_lock();
    VitaAudioVoice *voice = voice_at(source);
    VitaAudioBuffer *buffer = voice ? voice->buffer : NULL;
    bool queued = false;
    if (buffer && !voice->playing && !voice->streaming && buffer->refs == 1 && !buffer->pending
        && size == buffer->bytes && voice_loader.count < VOICE_JOBS && !voice_loader.failed) {
        const unsigned index = (voice_loader.head + voice_loader.count) % VOICE_JOBS;
        VoiceJob *job = &voice_loader.jobs[index];
        *job = (VoiceJob){.buffer = buffer, .offset = offset, .measure = measure,
            .queued_at = sceKernelGetProcessTimeWide()};
        strcpy(job->path, path);
        if (sceKernelSignalSema(voice_wake, 1) >= 0) {
            ++buffer->refs;
            buffer->pending = true;
            ++voice_loader.count;
            ++voice_loader.submitted;
            queued = true;
        }
    }
    vita_audio_unlock();
    if (queued && measure) fprintf(report, "wave_async_queue path=%s offset=%u bytes=%u\n", path, offset, size);
    return queued;
}

bool win32_audio_load_wave(Win32Files *files, uint32_t source, uint32_t handle, uint32_t offset, uint32_t size)
{
    VitaAudioVoice *voice = voice_at(source);
    // The game has just allocated this source and publishes it after the load.
    if (!voice || voice->playing || voice->streaming || !voice->buffer || voice->buffer->refs != 1 || voice->buffer->pending
        || !size || size != voice->buffer->bytes
        || !win32_file_read_wave(files, handle, offset, voice->buffer->samples, size)) return false;

    if (files->measure_wave_io) {
        const char *path = win32_file_wav_path(files, handle);
        if (path && (strstr(path, "/Voice/") || strstr(path, "/voice/"))) {
            fprintf(report, "wave_bulk_voice path=%s offset=%u bytes=%u hash=%08x\n",
                path, offset, size, wave_pcm_hash(voice->buffer));
        }
    }
    return true;
}

static uint32_t device_call(uc_engine *uc, unsigned slot, const uint32_t *a)
{
    switch (slot) {
    case 0: {
        uint8_t iid[16];
        if (!a[1] || uc_mem_read(uc, a[1], iid, sizeof(iid)) != UC_ERR_OK) return E_ARGUMENT;
        if (!memcmp(iid, listener_iid, sizeof(iid)) && write_word(uc, a[2], LISTENER_OBJECT)) {
            ++listener_refs;
            return OK;
        }
        if (!memcmp(iid, a3d_iid, sizeof(iid)) && write_word(uc, a[2], DEVICE_OBJECT)) {
            ++device_refs;
            return OK;
        }
        write_word(uc, a[2], 0);
        return E_INTERFACE;
    }
    case 1: return ++device_refs;
    case 2: return device_refs ? --device_refs : 0;
    case 9: case 13: case 15: case 19: case 23: case 27: case 32: case 34: return OK;
    case 11: {
        const uint32_t caps[9] = {0x24, 0x28, 0, 0, 2, 11025, 48000, VITA_AUDIO_VOICES, VITA_AUDIO_VOICES};
        return a[1] && uc_mem_write(uc, a[1], caps, sizeof(caps)) == UC_ERR_OK ? OK : E_ARGUMENT;
    }
    case 17: {
        VitaAudioVoice *voice = new_voice(uc, a[2]);
        if (!voice) return E_NO_MEMORY;
        voice->streaming = (a[1] & 4) != 0;
        return OK;
    }
    case 18: {
        const VitaAudioVoice *original = voice_at(a[1]);
        if (!original || original->streaming || !original->buffer) return E_ARGUMENT;
        VitaAudioVoice *copy = new_voice(uc, a[2]);
        if (!copy) return E_NO_MEMORY;
        *copy = *original;
        ++copy->buffer->refs;
        copy->position = copy->fraction = copy->previous_left = copy->previous_right = 0;
        copy->refs = 1;
        copy->playing = false;
        return OK;
    }
    case 25: vita_audio_master = clip(as_float(a[1]), 0, 2); return OK;
    case 26: return write_float(uc, a[1], vita_audio_master) ? OK : E_ARGUMENT;
    case 36: vita_audio_distance_scale = clip(as_float(a[1]), 0.01f, 32); return OK;
    default: return E_UNIMPLEMENTED;
    }
}

static uint32_t listener_call(uc_engine *uc, unsigned slot, const uint32_t *a)
{
    (void)uc;
    switch (slot) {
    case 1: return ++listener_refs;
    case 2: return listener_refs ? --listener_refs : 0;
    case 3:
        for (unsigned i = 0; i < 3; ++i) vita_audio_listener[i] = clip(as_float(a[i + 1]), -1000000, 1000000);
        return OK;
    case 11: {
        const float fx = as_float(a[1]), fy = as_float(a[2]), fz = as_float(a[3]);
        const float ux = as_float(a[4]), uy = as_float(a[5]), uz = as_float(a[6]);
        const float cross[] = {fy * uz - fz * uy, fz * ux - fx * uz, fx * uy - fy * ux};
        const float length = sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
        if (isfinite(length) && length > 0.001f) {
            for (unsigned i = 0; i < 3; ++i) vita_audio_right[i] = cross[i] / length;
        }
        return OK;
    }
    case 15: return OK; // The game still supplies velocity. The mixer uses the original pitch and spatial attenuation.
    default: return E_UNIMPLEMENTED;
    }
}

static uint32_t lock_buffer(uc_engine *uc, VitaAudioVoice *voice, const uint32_t *a)
{
    VitaAudioBuffer *buffer = voice->buffer;
    if (!buffer || buffer->pending || lock_region.voice || a[1] >= buffer->bytes || !a[2] || a[2] > buffer->bytes) return E_ARGUMENT;
    const unsigned first = a[2] > buffer->bytes - a[1] ? buffer->bytes - a[1] : a[2];
    const unsigned second = a[2] - first;
    if (second && (!a[5] || !a[6])) return E_ARGUMENT;
    if (!write_word(uc, a[3], SCRATCH) || !write_word(uc, a[4], first)
        || (a[5] && !write_word(uc, a[5], second ? SCRATCH + first : 0))
        || (a[6] && !write_word(uc, a[6], second))
        || uc_mem_write(uc, SCRATCH, (uint8_t *)buffer->samples + a[1], first) != UC_ERR_OK
        || (second && uc_mem_write(uc, SCRATCH + first, buffer->samples, second) != UC_ERR_OK)) {
        return E_ARGUMENT;
    }
    lock_region.voice = voice;
    tried_music_binding = false;
    lock_region.start = a[1];
    lock_region.first = first;
    lock_region.second = second;
    return OK;
}

static uint32_t unlock_buffer(uc_engine *uc, VitaAudioVoice *voice, const uint32_t *a)
{
    if (lock_region.voice != voice || a[1] != SCRATCH || a[2] > lock_region.first || a[4] > lock_region.second
        || (a[4] && a[3] != SCRATCH + lock_region.first)) return E_ARGUMENT;
    VitaAudioBuffer *buffer = voice->buffer;
    if (buffer->refs > 1) {
        VitaAudioBuffer *copy = malloc(sizeof(*copy) + buffer->bytes);
        if (!copy) {
            lock_region.voice = NULL;
            return E_NO_MEMORY;
        }
        memcpy(copy, buffer, sizeof(*copy) + buffer->bytes);
        copy->refs = 1;
        vita_audio_drop_buffer(buffer);
        voice->buffer = buffer = copy;
    }
    const bool ok = (!a[2] || uc_mem_read(uc, SCRATCH, (uint8_t *)buffer->samples + lock_region.start, a[2]) == UC_ERR_OK)
        && (!a[4] || uc_mem_read(uc, SCRATCH + lock_region.first, buffer->samples, a[4]) == UC_ERR_OK);
    lock_region.voice = NULL;
    if (ok && voice->streaming) ++stream_refills;
    return ok ? OK : E_ARGUMENT;
}

static void release_data(VitaAudioVoice *voice)
{
    if (lock_region.voice == voice) lock_region.voice = NULL;
    if (voice->streaming) {
        vita_audio_release_music(voice);
        vita_audio_clear_stream_event();
    }
    vita_audio_drop_buffer(voice->buffer);
    voice->buffer = NULL;
    voice->playing = false;
    voice->position = voice->fraction = 0;
}

static uint32_t source_call(uc_engine *uc, unsigned slot, const uint32_t *a)
{
    VitaAudioVoice *voice = voice_at(a[0]);
    if (!voice) return E_ARGUMENT;
    switch (slot) {
    case 1: return ++voice->refs;
    case 2:
        if (--voice->refs == 0) release_data(voice);
        return voice->refs;
    case 5: {
        unsigned bytes_per_frame = voice->channels * sizeof(int16_t);
        if (!bytes_per_frame || !a[1] || a[1] > SCRATCH_BYTES || a[1] % bytes_per_frame) return E_ARGUMENT;
        VitaAudioBuffer *buffer = calloc(1, sizeof(*buffer) + a[1]);
        if (!buffer) return E_NO_MEMORY;
        buffer->refs = 1;
        buffer->bytes = a[1];
        release_data(voice);
        voice->buffer = buffer;
        ++allocations;
        return OK;
    }
    case 6: release_data(voice); return OK;
    case 7: {
        struct { uint16_t encoding, channels; uint32_t rate, avg; uint16_t step, bits; } format;
        if (!a[1] || voice->buffer || uc_mem_read(uc, a[1], &format, sizeof(format)) != UC_ERR_OK
            || format.encoding != 1 || (format.channels != 1 && format.channels != 2) || format.bits != 16
            || format.step != format.channels * 2 || format.rate < 8000 || format.rate > 48000) return E_ARGUMENT;
        voice->rate = format.rate;
        voice->channels = format.channels;
        set_step(voice);
        return OK;
    }
    case 9: return voice->buffer ? voice->buffer->bytes : 0;
    case 10: return write_word(uc, a[1], (voice->channels == 2) | (voice->streaming ? 4 : 0)) ? OK : E_ARGUMENT;
    case 11: return lock_buffer(uc, voice, a);
    case 12: return unlock_buffer(uc, voice, a);
    case 13:
        if (!voice->buffer) return E_ARGUMENT;
        if (voice->position * voice->channels * 2 >= voice->buffer->bytes) voice->position = voice->fraction = 0;
        voice->playing = true;
        voice->loop = a[1] != 0;
        if (voice->streaming) {
            uint32_t file_loop = 0;
            uc_mem_read(uc, 0x004eb408, &file_loop, sizeof(file_loop));
            vita_audio_start_music(voice, file_loop != 0);
        }
        ++play_count;
        loop_count += voice->loop && !voice->streaming;
        stream_count += voice->streaming;
        vita_audio_wake();
        return OK;
    case 14: voice->playing = false; vita_audio_reset_music(voice); return OK;
    case 15: voice->position = voice->fraction = 0; vita_audio_reset_music(voice); return OK;
    case 18:
        if (!voice->buffer || a[1] >= voice->buffer->bytes) return E_ARGUMENT;
        voice->position = a[1] / (voice->channels * 2);
        voice->fraction = 0;
        return OK;
    case 19: return write_word(uc, a[1], voice->position * voice->channels * 2) ? OK : E_ARGUMENT;
    case 20:
        for (unsigned i = 0; i < 3; ++i) voice->location[i] = clip(as_float(a[i + 1]), -1000000, 1000000);
        voice->spatial = voice->channels == 1 && !(voice->render_mode & 0x20);
        return OK;
    case 32: return OK;
    case 38:
        voice->min_distance = clip(as_float(a[1]), 0.01f, 1000000.0f);
        voice->max_distance = clip(as_float(a[2]), voice->min_distance, 1000000.0f);
        return OK;
    case 40: voice->gain = clip(as_float(a[1]), 0, 2); return OK;
    case 41: return write_float(uc, a[1], voice->gain) ? OK : E_ARGUMENT;
    case 42: voice->pitch = clip(as_float(a[1]), 0.125f, 4); set_step(voice); return OK;
    case 44: return OK;
    case 46: voice->distance_scale = clip(as_float(a[1]), 0.01f, 32); return OK;
    case 52:
        voice->render_mode = a[1];
        if (a[1] & 0x20) voice->spatial = false;
        return OK;
    case 53: return write_word(uc, a[1], voice->render_mode) ? OK : E_ARGUMENT;
    case 56: return write_word(uc, a[1], voice->playing && voice->buffer && !voice->buffer->failed ? 1 : 0) ? OK : E_ARGUMENT;
    case 57: {
        float values[2];
        if (a[1] != 2 || uc_mem_read(uc, a[2], values, sizeof(values)) != UC_ERR_OK) return E_ARGUMENT;
        voice->pan_left = clip(values[0], 0, 1);
        voice->pan_right = clip(values[1], 0, 1);
        return OK;
    }
    case 59: return voice->streaming && win32_audio_event_handle(a[2]) ? OK : E_ARGUMENT;
    case 60: vita_audio_clear_stream_event(); return OK;
    default: return E_UNIMPLEMENTED;
    }
}

#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
// 11.43: what the game calls in every picture for each sounding channel (swrSound_Update, the tick), about 15 calls. Until 11.42 each
// took 25 to 40 us: the mutex is a kernel object that the mixer holds for a whole block, and the arguments went through the engine.
// These calls read or set single words of a voice. The game thread alone writes them, but for `playing`, which the mixer clears; the mixer
// takes each word once per block, so a block may mix the new left level with the old right one, as with two blocks. No mutex then.
// False: anything unusual, the old way answers. Marker audio-calls-old: the old way always.
static bool calls_old;
static unsigned quick_calls, slow_calls;

static bool quick_call(uint32_t pc, uint32_t sp, uint32_t *result, unsigned *argument_bytes)
{
    enum { SOURCE_THUNKS = WIN32_AUDIO_THUNKS + SOURCE * SLOTS * STRIDE, END_FRAME = WIN32_AUDIO_THUNKS + (DEVICE * SLOTS + 13) * STRIDE };
    const uint32_t *const frame = race_tick_mapped_read(sp, 4 * sizeof(*frame));  // return address, object, arguments
    if (!frame || (sp & 3) || pc % STRIDE) return false;
    if (pc == END_FRAME) {
        if (frame[1] != DEVICE_OBJECT) return false;
        *result = OK;
        *argument_bytes = method_args[DEVICE][13] * sizeof(*frame);
        return true;
    }
    const unsigned slot = (pc - SOURCE_THUNKS) / STRIDE;
    VitaAudioVoice *const voice = pc >= SOURCE_THUNKS ? voice_at(frame[1]) : NULL;
    if (!voice) return false;
    const uint32_t argument = frame[2];
    uint32_t *out;
    switch (slot) {
    case 40: voice->gain = clip(as_float(argument), 0, 2); break;
    case 42: voice->pitch = clip(as_float(argument), 0.125f, 4); set_step(voice); break;
    case 53: case 56:
        if (!argument || (argument & 3) || !(out = race_tick_mapped_write(argument, sizeof(*out)))) return false;
        *out = slot == 53 ? voice->render_mode
            : __atomic_load_n(&voice->playing, __ATOMIC_RELAXED) && voice->buffer && !voice->buffer->failed;
        break;
    case 57: {
        const float *const values = argument == 2 && !(frame[3] & 3) ? race_tick_mapped_read(frame[3], 2 * sizeof(*values)) : NULL;
        if (!values) return false;
        voice->pan_left = clip(values[0], 0, 1);
        voice->pan_right = clip(values[1], 0, 1);
        break;
    }
    default: return false;
    }
    *result = OK;
    *argument_bytes = method_args[SOURCE][slot] * sizeof(*frame);
    return true;
}
#endif

bool win32_audio_call(uc_engine *uc, uint32_t pc, uint32_t sp, uint32_t *result, unsigned *argument_bytes)
{
#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
    if (!calls_old && quick_call(pc, sp, result, argument_bytes)) {
        ++quick_calls;
        return true;
    }
    ++slow_calls;
#endif
    const uint32_t offset = pc - WIN32_AUDIO_THUNKS;
    if (offset % STRIDE || offset >= INTERFACES * SLOTS * STRIDE) return false;
    const unsigned interface = offset / (SLOTS * STRIDE), slot = (offset / STRIDE) % SLOTS;
    const unsigned argc = method_args[interface][slot];
    uint32_t frame[9];
    if (!argc || uc_mem_read(uc, sp, frame, (argc + 1) * sizeof(*frame)) != UC_ERR_OK) return false;
    *argument_bytes = argc * sizeof(*frame);
    const uint32_t *a = frame + 1;
    vita_audio_lock();
    if (interface == DEVICE && a[0] == DEVICE_OBJECT) *result = device_call(uc, slot, a);
    else if (interface == LISTENER && a[0] == LISTENER_OBJECT) *result = listener_call(uc, slot, a);
    else if (interface == SOURCE) *result = source_call(uc, slot, a);
    else *result = E_ARGUMENT;
    vita_audio_unlock();
    if ((*result & 0x80000000u) && unsupported_count++ < 24) {
        fprintf(report, "win32_audio_method_error interface=%u slot=%u result=%08x return=%08x\n", interface, slot, *result, frame[0]);
    }
    return true;
}

static void on_audio_call(uc_engine *uc, uint64_t pc, uint32_t size, void *unused)
{
    (void)size;
    (void)unused;
    uint32_t sp, result;
    unsigned bytes;
    if (uc_reg_read(uc, UC_X86_REG_ESP, &sp) != UC_ERR_OK || !win32_audio_call(uc, pc, sp, &result, &bytes)
        || uc_reg_write(uc, UC_X86_REG_EAX, &result) != UC_ERR_OK) {
        fprintf(report, "error=win32_audio_call pc=%08x\n", (unsigned)pc);
        uc_emu_stop(uc);
    }
}

bool win32_audio_install(uc_engine *uc, FILE *log)
{
    report = log;
    uint8_t code[INTERFACES * SLOTS * STRIDE];
    uint32_t tables[INTERFACES][SLOTS];
    memset(code, 0xf4, sizeof(code));
    for (unsigned type = 0; type < INTERFACES; ++type) {
        for (unsigned slot = 0; slot < SLOTS; ++slot) {
            const unsigned offset = (type * SLOTS + slot) * STRIDE;
            const unsigned count = method_args[type][slot];
            tables[type][slot] = WIN32_AUDIO_THUNKS + offset;
            if (count) {
                code[offset] = 0xc2; // ret imm16
                code[offset + 1] = count * sizeof(uint32_t);
                code[offset + 2] = 0;
            }
        }
    }
    uc_hook hook;
    static uint8_t objects[PAGE] __attribute__((aligned(PAGE)));
    if (uc_mem_read(uc, 0x004ae158, listener_iid, sizeof(listener_iid)) != UC_ERR_OK
        || uc_mem_map(uc, WIN32_AUDIO_THUNKS, PAGE, UC_PROT_READ | UC_PROT_EXEC) != UC_ERR_OK
        || uc_mem_map_ptr(uc, OBJECTS, PAGE, UC_PROT_READ, objects) != UC_ERR_OK
        || uc_mem_map(uc, SCRATCH, SCRATCH_BYTES, UC_PROT_READ | UC_PROT_WRITE) != UC_ERR_OK
        || uc_mem_write(uc, WIN32_AUDIO_THUNKS, code, sizeof(code)) != UC_ERR_OK
        || uc_mem_write(uc, OBJECTS, tables, sizeof(tables)) != UC_ERR_OK
        || !write_word(uc, DEVICE_OBJECT, OBJECTS + DEVICE * SLOTS * sizeof(uint32_t))
        || !write_word(uc, LISTENER_OBJECT, OBJECTS + LISTENER * SLOTS * sizeof(uint32_t))) return false;
    for (unsigned i = 0; i < VITA_AUDIO_VOICES; ++i) {
        if (!write_word(uc, SOURCE_OBJECTS + i * OBJECT_STRIDE, OBJECTS + SOURCE * SLOTS * sizeof(uint32_t))) return false;
    }
#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
    calls_old = sceIoRemove("ux0:/data/SW_RACER/audio-calls-old.txt") >= 0;
    fprintf(log, "audio_calls=%s\n", calls_old ? "old" : "quick");
    if (!calls_old) race_tick_method_page(OBJECTS, objects);
#endif
    return uc_hook_add(uc, &hook, UC_HOOK_CODE, on_audio_call, NULL,
        WIN32_AUDIO_THUNKS, WIN32_AUDIO_THUNKS + sizeof(code) - 1) == UC_ERR_OK;
}

bool win32_audio_create(uc_engine *uc, const uint8_t clsid[16], const uint8_t iid[16], uint32_t destination)
{
    if (!vita_audio_available() || memcmp(clsid, a3d_class, 16) || memcmp(iid, a3d_iid, 16)
        || !write_word(uc, destination, DEVICE_OBJECT)) return false;
    ++device_refs;
    device_active = true;
    fputs("win32_audio_device=ready\n", report);
    return true;
}

uint32_t win32_audio_create_event(const uint32_t *a)
{
    if (!device_active || a[0] || a[1] || a[2] || a[3]) return 0;
    for (unsigned i = 0; i < EVENT_LIMIT; ++i) {
        if (!(events & (1u << i))) {
            events |= 1u << i;
            return EVENT_HANDLE + i;
        }
    }
    return 0;
}

uint32_t win32_audio_create_thread(uc_engine *uc, const uint32_t *a)
{
    if (!device_active || a[2] != WIN32_AUDIO_THREAD || a[4]) return 0;
    if (a[5] && !write_word(uc, a[5], 2)) return 0;
    // The game thread pumps the original refill routine when the native cursor crosses a half-buffer.
    return THREAD_HANDLE;
}

bool win32_audio_event_handle(uint32_t handle)
{
    const uint32_t index = handle - EVENT_HANDLE;
    return device_active && index < EVENT_LIMIT && (events & (1u << index));
}

bool win32_audio_thread_handle(uint32_t handle) { return device_active && handle == THREAD_HANDLE; }

bool win32_audio_close_handle(uint32_t handle)
{
    if (win32_audio_event_handle(handle)) {
        events &= ~(1u << (handle - EVENT_HANDLE));
        return true;
    }
    return win32_audio_thread_handle(handle);
}

void win32_audio_read_wav(const char *path)
{
    if (!path || !lock_region.voice || !lock_region.voice->streaming || lock_region.start || tried_music_binding) return;
    tried_music_binding = true;
    if (vita_audio_bind_music(lock_region.voice, path)) {
        fprintf(report, "win32_audio_native_music path=%s\n", path);
    } else {
        vita_audio_lock();
        vita_audio_release_music(lock_region.voice);
        vita_audio_unlock();
    }
}

void win32_audio_report(FILE *log, unsigned frame)
{
    const unsigned queued = voice_loader.submitted, ready = voice_loader.ready, failed = voice_loader.failed;
    const unsigned max_us = voice_loader.max_us;
    const uint32_t hash = voice_loader.last_hash;
    fprintf(log, "win32_audio frame=%u allocations=%u plays=%u loops=%u stream_plays=%u stream_refills=%u method_errors=%u"
        " async_queued=%u async_ready=%u async_failed=%u async_max_us=%u async_hash=%08" PRIx32 " async_core_mask=0x%x\n",
        frame, allocations, play_count, loop_count, stream_count, stream_refills, unsupported_count,
        queued, ready, failed, max_us, hash, atomic_load_explicit(&voice_loader.observed_cores, memory_order_relaxed));
#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
    fprintf(log, "audio_calls frame=%u quick=%u slow=%u\n", frame, quick_calls, slow_calls);
#endif
}
