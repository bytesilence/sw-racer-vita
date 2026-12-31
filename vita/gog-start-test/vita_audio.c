#include "vita_audio.h"
#include "thread_load.h"

#include <inttypes.h>
#include <math.h>
#include <psp2/io/fcntl.h>
#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum { BLOCK = 512, Q = 4096, FRACTION_BITS = 16, FRACTION_ONE = 1 << FRACTION_BITS };

VitaAudioVoice vita_audio_voices[VITA_AUDIO_VOICES];
float vita_audio_master = 1.0f, vita_audio_listener[3], vita_audio_right[3] = {1.0f, 0, 0}, vita_audio_distance_scale = 1.0f;
static SceUID worker = -1, wake = -1, mutex = -1;
static int port = -1;
static atomic_bool stopping, stream_event;
static atomic_uint output_blocks, stream_blocks, mixed_peak, max_voices, native_refills, music_errors;
static atomic_int output_error;
static atomic_uint mixer_cores, mixer_affinity, mixer_id, music_cores, music_affinity, music_id;

enum {
    AUDIO_TRACE_SCOPES = 128, AUDIO_TRACE_EVENTS = 512,
    AUDIO_TRACE_LOCK_US = 2000, AUDIO_TRACE_SCOPE_US = 8000,
    AUDIO_TRACE_IO_US = 8000, AUDIO_TRACE_OUTPUT_US = 20000,
};
typedef enum { AUDIO_TRACE_MUTEX, AUDIO_TRACE_MIXER, AUDIO_TRACE_MUSIC } AudioTraceKind;
typedef struct {
    uint64_t begin, split, end;
    unsigned first_frame, last_frame, thread;
    AudioTraceKind kind;
} AudioTraceEvent;
typedef struct {
    uint64_t begin, end, wait_us, hold_us, max_wait_us, max_hold_us;
    unsigned frame, locks;
} AudioTraceScope;
typedef struct { uint64_t begin, acquired; unsigned frame; } AudioTraceLock;

static atomic_bool trace_audio;
static atomic_uint trace_frame, trace_game_thread, trace_event_count;
static AudioTraceEvent trace_events[AUDIO_TRACE_EVENTS];
// Only the game thread updates the open scope. The audio mutex protects the
// current lock owner's timestamps until that owner copies them before unlock.
static AudioTraceScope trace_scope, trace_scopes[AUDIO_TRACE_SCOPES];
static unsigned trace_scope_count, trace_scope_unfinished;
static AudioTraceLock trace_held;

void vita_audio_trace_enable(void)
{
    atomic_store_explicit(&trace_audio, true, memory_order_relaxed);
}

void vita_audio_trace_begin(unsigned render_frame)
{
    if (!render_frame || !atomic_load_explicit(&trace_audio, memory_order_relaxed)) return;
    trace_scope_unfinished += trace_scope.frame != 0;
    trace_scope = (AudioTraceScope){.frame = render_frame, .begin = sceKernelGetSystemTimeWide()};
    atomic_store_explicit(&trace_game_thread, (unsigned)sceKernelGetThreadId(), memory_order_relaxed);
    atomic_store_explicit(&trace_frame, render_frame, memory_order_release);
}

void vita_audio_trace_end(void)
{
    if (!trace_scope.frame) return;
    trace_scope.end = sceKernelGetSystemTimeWide();
    atomic_store_explicit(&trace_frame, 0, memory_order_release);
    if (trace_scope.end - trace_scope.begin >= AUDIO_TRACE_SCOPE_US
        || trace_scope.wait_us >= AUDIO_TRACE_LOCK_US || trace_scope.hold_us >= AUDIO_TRACE_LOCK_US) {
        const unsigned index = trace_scope_count++;
        if (index < AUDIO_TRACE_SCOPES) trace_scopes[index] = trace_scope;
    }
    trace_scope.frame = 0;
}

static void record_audio_event(AudioTraceEvent event)
{
    const unsigned index = atomic_fetch_add_explicit(&trace_event_count, 1, memory_order_relaxed);
    if (index < AUDIO_TRACE_EVENTS) trace_events[index] = event;
}

static void record_audio_lock(AudioTraceLock lock, uint64_t end)
{
    const uint64_t wait = lock.acquired - lock.begin, hold = end - lock.acquired;
    const unsigned frame = atomic_load_explicit(&trace_frame, memory_order_acquire);
    const bool slow = wait >= AUDIO_TRACE_LOCK_US || hold >= AUDIO_TRACE_LOCK_US;
    if (!slow && !frame) return;
    const unsigned thread = (unsigned)sceKernelGetThreadId();
    if (frame && thread == atomic_load_explicit(&trace_game_thread, memory_order_relaxed)) {
        ++trace_scope.locks;
        trace_scope.wait_us += wait;
        trace_scope.hold_us += hold;
        if (wait > trace_scope.max_wait_us) trace_scope.max_wait_us = wait;
        if (hold > trace_scope.max_hold_us) trace_scope.max_hold_us = hold;
    }
    if (slow) {
        record_audio_event((AudioTraceEvent){lock.begin, lock.acquired, end,
            lock.frame, frame, thread, AUDIO_TRACE_MUTEX});
    }
}

static void report_audio_trace(FILE *log)
{
    if (!atomic_exchange_explicit(&trace_audio, false, memory_order_relaxed)) return;
    const unsigned events = atomic_load_explicit(&trace_event_count, memory_order_relaxed);
    const unsigned kept_events = events < AUDIO_TRACE_EVENTS ? events : AUDIO_TRACE_EVENTS;
    const unsigned kept_scopes = trace_scope_count < AUDIO_TRACE_SCOPES ? trace_scope_count : AUDIO_TRACE_SCOPES;
    fprintf(log, "audio_trace scopes=%u events=%u dropped_scopes=%u dropped_events=%u unfinished_scopes=%u"
        " game_thread=%u lock_min_us=%u scope_min_us=%u music_min_us=%u output_min_us=%u\n", kept_scopes, kept_events,
        trace_scope_count - kept_scopes, events - kept_events, trace_scope_unfinished + (trace_scope.frame != 0),
        atomic_load_explicit(&trace_game_thread, memory_order_relaxed),
        AUDIO_TRACE_LOCK_US, AUDIO_TRACE_SCOPE_US, AUDIO_TRACE_IO_US, AUDIO_TRACE_OUTPUT_US);
    for (unsigned i = 0; i < kept_scopes; ++i) {
        const AudioTraceScope *scope = &trace_scopes[i];
        fprintf(log, "audio_trace_scope frame=%u begin_us=%" PRIu64 " end_us=%" PRIu64
            " locks=%u wait_us=%" PRIu64 " hold_us=%" PRIu64 " max_wait_us=%" PRIu64 " max_hold_us=%" PRIu64 "\n",
            scope->frame, scope->begin, scope->end, scope->locks, scope->wait_us, scope->hold_us,
            scope->max_wait_us, scope->max_hold_us);
    }
    static const char *const names[] = {"mutex", "mixer", "music_read"};
    for (unsigned i = 0; i < kept_events; ++i) {
        const AudioTraceEvent *event = &trace_events[i];
        fprintf(log, "audio_trace_event kind=%s thread=%u first_frame=%u last_frame=%u"
            " begin_us=%" PRIu64 " split_us=%" PRIu64 " end_us=%" PRIu64 "\n",
            names[event->kind], event->thread, event->first_frame, event->last_frame,
            event->begin, event->split, event->end);
    }
}

static void sample_audio_core(atomic_uint *cores, atomic_uint *affinity, atomic_uint *id)
{
    const SceUID thread = sceKernelGetThreadId();
    SceKernelThreadInfo info = {.size = sizeof(info)};
    if (sceKernelGetThreadInfo(thread, &info) == 0) {
        if ((unsigned)info.currentCpuId < 4) atomic_fetch_or_explicit(cores, 1u << info.currentCpuId, memory_order_relaxed);
        atomic_store_explicit(affinity, info.currentCpuAffinityMask, memory_order_relaxed);
        atomic_store_explicit(id, thread, memory_order_relaxed);
    }
}
static atomic_uint async_voices_mixed;
static int16_t output[2][BLOCK * 2] __attribute__((aligned(64)));
static int32_t mix[BLOCK * 2];

static struct {
    VitaAudioVoice *voice;
    FILE *file;
    uint32_t offset, bytes, remaining, played;
    unsigned payload_frames;
    bool started, primed, loop, failed, prefetch;
} music;

enum { MUSIC_RING_FRAMES = 32768, MUSIC_READ_FRAMES = 4096, MUSIC_PATH_BYTES = 256 };
static SceUID music_worker = -1, music_wake = -1;
// Both threads hold the audio mutex while publishing or consuming the PCM.
static struct {
    unsigned generation, first, ready, starved, filled, active_blocks, max_fill;
    uint32_t read_us;
    bool stop;
    char path[MUSIC_PATH_BYTES];
    int16_t pcm[MUSIC_RING_FRAMES][2];
} music_ring;

static void reset_prefetch(void)
{
    ++music_ring.generation;
    music_ring.first = music_ring.ready = 0;
    if (music_wake >= 0) sceKernelSignalSema(music_wake, 1);
}

static bool music_read_chunk(SceUID file, uint32_t start, void *data, unsigned bytes)
{
    uint8_t *target = data;
    while (bytes) {
        const int got = sceIoPread(file, target, bytes, start);
        if (got <= 0 || (unsigned)got > bytes) return false;
        target += got;
        start += got;
        bytes -= got;
    }
    return true;
}

static int prefetch_music(SceSize args, void *data)
{
    (void)args;
    (void)data;
    static int16_t block[MUSIC_READ_FRAMES][2];
    unsigned generation = 0;
    uint32_t offset = 0;
    SceUID file = -1;
    unsigned requests = 0;
    while (sceKernelWaitSema(music_wake, 1, NULL) >= 0) {
        if (!(requests++ % 128)) sample_audio_core(&music_cores, &music_affinity, &music_id);
        for (;;) {
            char path[MUSIC_PATH_BYTES];
            vita_audio_lock();
            const bool stopping_read = music_ring.stop;
            const unsigned request = music_ring.generation;
            const bool bound = music.prefetch && !music.failed;
            const bool room = music_ring.ready <= MUSIC_RING_FRAMES - MUSIC_READ_FRAMES;
            const uint32_t start = music.offset, bytes = music.bytes;
            if (bound && generation != request) memcpy(path, music_ring.path, sizeof(path));
            vita_audio_unlock();

            if (stopping_read) goto finished;
            if (!bound) {
                if (file >= 0) sceIoClose(file);
                file = -1;
                break;
            }
            if (!room) break;
            const uint64_t began = sceKernelGetSystemTimeWide();
            const bool trace = atomic_load_explicit(&trace_audio, memory_order_relaxed);
            const unsigned first_frame = trace ? atomic_load_explicit(&trace_frame, memory_order_acquire) : 0;
            if (generation != request) {
                if (file >= 0) sceIoClose(file);
                file = sceIoOpen(path, SCE_O_RDONLY, 0);
                generation = request;
                offset = 0;
            }
            unsigned loaded = 0;
            while (file >= 0 && loaded < sizeof(block)) {
                unsigned count = sizeof(block) - loaded;
                if (count > bytes - offset) count = bytes - offset;
                if (!music_read_chunk(file, start + offset, (uint8_t *)block + loaded, count)) break;
                loaded += count;
                offset += count;
                if (offset == bytes) offset = 0;
            }
            const uint64_t ended = sceKernelGetSystemTimeWide();
            const uint32_t elapsed = ended - began;
            if (trace && elapsed >= AUDIO_TRACE_LOCK_US) {
                const unsigned last_frame = atomic_load_explicit(&trace_frame, memory_order_acquire);
                if (first_frame || last_frame || elapsed >= AUDIO_TRACE_IO_US) {
                    record_audio_event((AudioTraceEvent){began, 0, ended,
                        first_frame, last_frame, (unsigned)sceKernelGetThreadId(), AUDIO_TRACE_MUSIC});
                }
            }
            vita_audio_lock();
            if (request == music_ring.generation) {
                if (elapsed > music_ring.read_us) music_ring.read_us = elapsed;
                if (loaded == sizeof(block)) {
                    const unsigned tail = (music_ring.first + music_ring.ready) & (MUSIC_RING_FRAMES - 1);
                    unsigned count = MUSIC_RING_FRAMES - tail;
                    if (count > MUSIC_READ_FRAMES) count = MUSIC_READ_FRAMES;
                    memcpy(music_ring.pcm + tail, block, count * sizeof(block[0]));
                    memcpy(music_ring.pcm, block + count, (MUSIC_READ_FRAMES - count) * sizeof(block[0]));
                    music_ring.ready += MUSIC_READ_FRAMES;
                    if (music_ring.ready > music_ring.max_fill) music_ring.max_fill = music_ring.ready;
                    ++music_ring.filled;
                    atomic_fetch_add_explicit(&native_refills, 1, memory_order_relaxed);
                } else {
                    music.failed = true;
                    atomic_fetch_add_explicit(&music_errors, 1, memory_order_relaxed);
                }
            }
            vita_audio_unlock();
        }
    }
finished:
    if (file >= 0) sceIoClose(file);
    return 0;
}

static void start_prefetch(FILE *log)
{
    music_ring.stop = false;
    music_wake = sceKernelCreateSema("RacerMusicRead", 0, 0, 1, NULL);
    if (music_wake < 0) {
        fprintf(log, "music_prefetch_worker=%d\n", (int)music_wake);
        return;
    }
    music_worker = sceKernelCreateThread("RacerMusicRead", prefetch_music, 0x10000108, 0x4000, 0,
        SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT, NULL);
    thread_load_note("RacerMusicRead", music_worker);
    const int status = music_worker < 0 ? music_worker : sceKernelStartThread(music_worker, 0, NULL);
    fprintf(log, "music_prefetch_worker=%d\n", status);
    if (status < 0) {
        if (music_worker >= 0) sceKernelDeleteThread(music_worker);
        sceKernelDeleteSema(music_wake);
        music_wake = music_worker = -1;
    }
}

static void stop_prefetch(FILE *log)
{
    if (music_worker < 0) return;
    vita_audio_lock();
    music_ring.stop = true;
    vita_audio_unlock();
    sceKernelSignalSema(music_wake, 1);
    sceKernelWaitThreadEnd(music_worker, NULL, NULL);
    sceKernelDeleteThread(music_worker);
    sceKernelDeleteSema(music_wake);
    music_wake = music_worker = -1;
    fprintf(log, "music_prefetch filled=%u max_fill_frames=%u starved=%u active_blocks=%u max_read_us=%" PRIu32 "\n",
        music_ring.filled, music_ring.max_fill, music_ring.starved, music_ring.active_blocks, music_ring.read_us);
}

static uint32_t little_endian32(const uint8_t *bytes)
{
    return bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static bool music_chunks(FILE *file, uint32_t *offset, uint32_t *bytes)
{
    uint8_t header[12], chunk[8];
    if (fread(header, 1, sizeof(header), file) != sizeof(header)
        || memcmp(header, "RIFF", 4) || memcmp(header + 8, "WAVE", 4)) return false;
    const uint32_t size = little_endian32(header + 4);
    if (size < 4 || size > 64 * 1024 * 1024) return false;
    uint32_t cursor = sizeof(header), end = size + 8;
    bool format = false;
    while (cursor <= end && end - cursor >= sizeof(chunk)) {
        if (fseek(file, cursor, SEEK_SET) || fread(chunk, 1, sizeof(chunk), file) != sizeof(chunk)) return false;
        cursor += sizeof(chunk);
        const uint32_t n = little_endian32(chunk + 4);
        if (n > end - cursor || (n & 1) > end - cursor - n) return false;
        if (!memcmp(chunk, "fmt ", 4)) {
            uint8_t fmt[16];
            if (n < sizeof(fmt) || fread(fmt, 1, sizeof(fmt), file) != sizeof(fmt)
                || fmt[0] != 1 || fmt[1] || fmt[2] != 2 || fmt[3]
                || little_endian32(fmt + 4) != 22050 || fmt[12] != 4 || fmt[13] || fmt[14] != 16 || fmt[15]) return false;
            format = true;
        } else if (!memcmp(chunk, "data", 4)) {
            if (!format || !n || n % 4) return false;
            *offset = cursor;
            *bytes = n;
            return true;
        }
        cursor += n + (n & 1);
    }
    return false;
}

bool vita_audio_bind_music(VitaAudioVoice *voice, const char *path)
{
    if (!voice->streaming || voice->channels != 2 || voice->rate != 22050) return false;
    FILE *file = fopen(path, "rb");
    uint32_t offset, bytes;
    if (!file || !music_chunks(file, &offset, &bytes)) {
        if (file) fclose(file);
        return false;
    }
    vita_audio_lock();
    if (music.file) fclose(music.file);
    memset(&music, 0, sizeof(music));
    const size_t path_bytes = strlen(path) + 1;
    music.voice = voice;
    music.prefetch = music_worker >= 0 && path_bytes <= sizeof(music_ring.path);
    music.file = music.prefetch ? NULL : file;
    music.offset = offset;
    music.bytes = bytes;
    music.payload_frames = bytes / 4;
    if (music.prefetch) memcpy(music_ring.path, path, path_bytes);
    const bool prefetch = music.prefetch;
    reset_prefetch();
    vita_audio_clear_stream_event();
    vita_audio_unlock();
    if (prefetch) fclose(file);
    return true;
}

void vita_audio_release_music(VitaAudioVoice *voice)
{
    if (music.voice != voice) return;
    if (music.file) fclose(music.file);
    memset(&music, 0, sizeof(music));
    reset_prefetch();
}

void vita_audio_reset_music(VitaAudioVoice *voice)
{
    if (music.voice == voice) {
        music.started = false;
        music.primed = false;
        music.played = 0;
        if (music.prefetch) {
            music.failed = false;
            reset_prefetch();
        }
    }
}

void vita_audio_start_music(VitaAudioVoice *voice, bool file_loop)
{
    if (music.voice == voice && !music.started) {
        if (music.prefetch && (music.played || music.failed)) {
            music.failed = false;
            reset_prefetch();
        }
        music.loop = file_loop;
        music.started = true;
        music.primed = false;
        music.failed = false;
        music.played = 0;
        vita_audio_clear_stream_event();
    }
}

static void refill_music(uint8_t *target, uint32_t bytes)
{
    uint32_t filled = 0;
    while (filled < bytes && !music.failed) {
        if (!music.remaining) {
            if (!music.loop) break;
            music.failed = fseek(music.file, music.offset, SEEK_SET) != 0;
            if (music.failed) break;
            music.remaining = music.bytes;
        }
        const uint32_t need = bytes - filled;
        const uint32_t count = need < music.remaining ? need : music.remaining;
        const size_t got = fread(target + filled, 1, count, music.file);
        music.remaining -= got;
        filled += got;
        music.failed = got != count;
    }
    if (music.failed) atomic_fetch_add_explicit(&music_errors, 1, memory_order_relaxed);
    memset(target + filled, 0, bytes - filled);
    if (filled) atomic_fetch_add_explicit(&native_refills, 1, memory_order_relaxed);
}

static float bounded(float x, float lower, float upper)
{
    return !(x >= lower) ? lower : x > upper ? upper : x;
}

static void voice_gain(const VitaAudioVoice *voice, int *left, int *right)
{
    // A film beside the loading: the game sets its master volume to 0.8 and then to 1 meanwhile (0x48496d, 0x421e90).
    float gain = voice->gain * (voice->film ? 1.0f : vita_audio_master) * 0.65f;
    float l = voice->pan_left, r = voice->pan_right;
    if (voice->spatial) {
        float delta[3];
        for (unsigned i = 0; i < 3; ++i) {
            delta[i] = voice->location[i] - vita_audio_listener[i];
        }
        const float distance = sqrtf(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
        const float pan = distance > 0.001f ? bounded((delta[0] * vita_audio_right[0] + delta[1] * vita_audio_right[1]
            + delta[2] * vita_audio_right[2]) / distance, -1.0f, 1.0f) : 0.0f;
        const float scaled = distance * vita_audio_distance_scale * voice->distance_scale;
        if (scaled > voice->min_distance) {
            gain *= voice->min_distance / fminf(scaled, voice->max_distance);
        }
        l *= 1.0f - fmaxf(pan, 0.0f);
        r *= 1.0f + fminf(pan, 0.0f);
    }
    *left = (int)(bounded(gain * l, 0, 2) * Q);
    *right = (int)(bounded(gain * r, 0, 2) * Q);
}

static inline int interpolate(int first, int second, uint32_t fraction)
{
    return first + ((second - first) * (int)(fraction >> 1) >> (FRACTION_BITS - 1));
}

static void mix_prefetched_music(VitaAudioVoice *voice)
{
    ++music_ring.active_blocks;
    if (music.failed) {
        voice->playing = music.started = false;
        return;
    }
    if (!music.primed) {
        voice->position = voice->fraction = 0;
        music.primed = true;
    }

    const uint32_t remaining = music.loop ? UINT32_MAX : music.payload_frames - music.played;
    uint32_t fraction = voice->fraction, read = music_ring.first, consumed = 0;
    const uint32_t step = voice->step;
    const unsigned lookahead = ((fraction + (BLOCK - 1) * step) >> FRACTION_BITS) + 2;
    const unsigned advance_frames = (fraction + BLOCK * step) >> FRACTION_BITS;
    const unsigned span = advance_frames > lookahead ? advance_frames : lookahead;
    const unsigned required = span < remaining ? span : remaining;
    if (music_ring.ready < required) {
        ++music_ring.starved;
        sceKernelSignalSema(music_wake, 1);
        return;
    }

    int l, r;
    voice_gain(voice, &l, &r);
    const int change_l = l - voice->previous_left, change_r = r - voice->previous_right;
    int left = voice->previous_left * BLOCK, right = voice->previous_right * BLOCK;
    for (unsigned i = 0; i < BLOCK && consumed < remaining; ++i) {
        const unsigned next = (read + 1) & (MUSIC_RING_FRAMES - 1);
        const bool has_next = consumed + 1 < remaining;
        const int first = interpolate(music_ring.pcm[read][0], has_next ? music_ring.pcm[next][0] : 0, fraction);
        const int second = interpolate(music_ring.pcm[read][1], has_next ? music_ring.pcm[next][1] : 0, fraction);
        left += change_l;
        right += change_r;
        mix[2 * i] += first * (left / BLOCK) / Q;
        mix[2 * i + 1] += second * (right / BLOCK) / Q;
        const uint32_t advance = fraction + step;
        consumed += advance >> FRACTION_BITS;
        read = (read + (advance >> FRACTION_BITS)) & (MUSIC_RING_FRAMES - 1);
        fraction = advance & (FRACTION_ONE - 1);
    }
    const unsigned used = consumed < remaining ? consumed : remaining;
    music_ring.first = (music_ring.first + used) & (MUSIC_RING_FRAMES - 1);
    music_ring.ready -= used;
    if (music_ring.ready <= MUSIC_RING_FRAMES - MUSIC_READ_FRAMES) sceKernelSignalSema(music_wake, 1);
    music.played += consumed;
    voice->position = (voice->position + consumed) % (voice->buffer->bytes / 4);
    voice->fraction = fraction;
    voice->previous_left = l;
    voice->previous_right = r;
    if (!music.loop && consumed >= remaining) voice->playing = music.started = false;
}

static void mix_voice(VitaAudioVoice *voice)
{
    const bool native_music = music.voice == voice && music.started;
    if (native_music && music.prefetch) {
        mix_prefetched_music(voice);
        return;
    }
    if (native_music && !music.primed) {
        music.remaining = music.bytes;
        music.failed = fseek(music.file, music.offset, SEEK_SET) != 0;
        refill_music((uint8_t *)voice->buffer->samples, voice->buffer->bytes);
        voice->position = voice->fraction = 0;
        music.primed = true;
    }
    const unsigned channels = voice->channels;
    const uint32_t length = voice->buffer->bytes / (channels * sizeof(int16_t));
    const int16_t *samples = voice->buffer->samples;
    const uint32_t initial = voice->position;
    uint32_t position = initial, fraction = voice->fraction;
    const uint32_t step = voice->step;
    const bool loop = native_music || voice->loop;
    uint32_t played = native_music ? music.played : 0;
    int l, r;
    voice_gain(voice, &l, &r);
    const int change_l = l - voice->previous_left, change_r = r - voice->previous_right;
    int left = voice->previous_left * BLOCK, right = voice->previous_right * BLOCK;
    for (unsigned i = 0; i < BLOCK && position < length; ++i) {
        if (native_music && !music.loop && played >= music.payload_frames) break;
        const uint32_t next = position + 1 < length ? position + 1 : loop ? 0 : position;
        const unsigned offset = position * channels, following = next * channels;
        const int first = interpolate(samples[offset], samples[following], fraction);
        const int second = channels == 1 ? first : interpolate(samples[offset + 1], samples[following + 1], fraction);
        left += change_l;
        right += change_r;
        mix[2 * i] += first * (left / BLOCK) / Q;
        mix[2 * i + 1] += second * (right / BLOCK) / Q;
        const uint32_t advance = fraction + step;
        position += advance >> FRACTION_BITS;
        played += advance >> FRACTION_BITS;
        fraction = advance & (FRACTION_ONE - 1);
        if (loop && position >= length) {
            position %= length;
        }
    }
    voice->position = position;
    voice->fraction = fraction;
    voice->playing = position < length;
    voice->previous_left = l;
    voice->previous_right = r;
    if (native_music) {
        music.played = played;
        if (music.failed || (!music.loop && played >= music.payload_frames)) {
            voice->playing = false;
            music.started = false;
        } else if ((initial < length / 2) != (position < length / 2)) {
            const uint32_t half = voice->buffer->bytes / 2;
            refill_music((uint8_t *)voice->buffer->samples + (initial < length / 2 ? 0 : half), half);
        }
    } else if (voice->streaming && (initial < length / 2) != (position < length / 2)) {
        atomic_store_explicit(&stream_event, true, memory_order_release);
    }
}

static void max_value(atomic_uint *field, unsigned value)
{
    if (value > atomic_load_explicit(field, memory_order_relaxed)) {
        atomic_store_explicit(field, value, memory_order_relaxed);
    }
}

static bool films_only;  // under the audio mutex
static bool kept;        // a film thread hangs and may still use the mutex, its voice and the semaphore
static bool measure_timing;
static struct {
    unsigned submissions, intervals, late, productive_late;
    uint64_t longest, gap_sum, max_output, max_mix, max_lock;
} timing;

void vita_audio_measure(void)
{
    measure_timing = true;
}

static int mix_worker(SceSize args, void *data)
{
    (void)args;
    (void)data;
    unsigned buffer = 0;
    int output_gain = Q;
    uint64_t previous_submit = 0, previous_output = 0;
    unsigned mixes = 0;
    while (!atomic_load_explicit(&stopping, memory_order_relaxed)) {
        if (!(mixes++ % 128)) sample_audio_core(&mixer_cores, &mixer_affinity, &mixer_id);
        unsigned active = 0;
        bool streaming = false;
        const bool timing_run = measure_timing;
        const bool trace = atomic_load_explicit(&trace_audio, memory_order_relaxed);
        const unsigned first_frame = trace ? atomic_load_explicit(&trace_frame, memory_order_acquire) : 0;
        const uint64_t began = timing_run || trace ? sceKernelGetSystemTimeWide() : 0;
        vita_audio_lock();
        const uint64_t locked = timing_run ? sceKernelGetSystemTimeWide() : 0;
        for (unsigned i = 0; i < VITA_AUDIO_VOICES; ++i) {
            VitaAudioVoice *voice = &vita_audio_voices[i];
            if (voice->playing && voice->film == films_only && voice->buffer && !voice->buffer->pending && !voice->buffer->failed) {
                if (voice->buffer->async_unmixed) {
                    voice->buffer->async_unmixed = false;
                    atomic_fetch_add_explicit(&async_voices_mixed, 1, memory_order_relaxed);
                }
                if (active++ == 0) {
                    memset(mix, 0, sizeof(mix));
                }
                streaming |= voice->streaming;
                mix_voice(voice);
            }
        }
        vita_audio_unlock();
        if (!active) {
            previous_submit = 0;
            sceKernelWaitSema(wake, 1, NULL);
            continue;
        }
        int peak = 0;
        for (unsigned i = 0; i < BLOCK * 2; ++i) {
            const int level = abs(mix[i]);
            if (level > peak) peak = level;
        }
        const int desired = peak > 30000 ? 30000 * Q / peak : Q;
        output_gain += desired < output_gain ? desired - output_gain : (desired - output_gain + 7) / 8;
        for (unsigned i = 0; i < BLOCK * 2; ++i) {
            output[buffer][i] = mix[i] * output_gain / Q;
        }
        const uint64_t submitted = began ? sceKernelGetSystemTimeWide() : 0;
        const int result = sceAudioOutOutput(port, output[buffer]);
        const uint64_t ended = submitted ? sceKernelGetSystemTimeWide() : 0;
        if (trace && (submitted - began >= AUDIO_TRACE_LOCK_US || ended - submitted >= AUDIO_TRACE_OUTPUT_US)) {
            record_audio_event((AudioTraceEvent){began, submitted, ended, first_frame,
                atomic_load_explicit(&trace_frame, memory_order_acquire), (unsigned)sceKernelGetThreadId(), AUDIO_TRACE_MIXER});
        }
        if (timing_run && submitted) {
            const uint64_t output_us = ended - submitted;
            const uint64_t lock_us = locked - began, mix_us = submitted - began;
            ++timing.submissions;
            if (previous_submit) {
                const uint64_t gap = submitted - previous_submit;
                ++timing.intervals;
                timing.gap_sum += gap;
                timing.late += gap > 12500;
                timing.productive_late += gap > previous_output + 10667;
                if (gap > timing.longest) timing.longest = gap;
            }
            if (output_us > timing.max_output) timing.max_output = output_us;
            if (mix_us > timing.max_mix) timing.max_mix = mix_us;
            if (lock_us > timing.max_lock) timing.max_lock = lock_us;
            previous_submit = submitted;
            previous_output = output_us;
        }
        if (result < 0) {
            atomic_store_explicit(&output_error, result, memory_order_relaxed);
            break;
        }
        atomic_fetch_add_explicit(&output_blocks, 1, memory_order_relaxed);
        if (streaming) atomic_fetch_add_explicit(&stream_blocks, 1, memory_order_relaxed);
        max_value(&max_voices, active);
        max_value(&mixed_peak, peak * output_gain / Q);
        buffer ^= 1;
    }
    return 0;
}

bool vita_audio_available(void) { return __atomic_load_n(&worker, __ATOMIC_RELAXED) >= 0; }
void vita_audio_lock(void)
{
    const bool trace = atomic_load_explicit(&trace_audio, memory_order_relaxed);
    const uint64_t begin = trace ? sceKernelGetSystemTimeWide() : 0;
    const unsigned frame = trace ? atomic_load_explicit(&trace_frame, memory_order_acquire) : 0;
    const int result = sceKernelLockMutex(mutex, 1, NULL);
    if (trace && result >= 0) trace_held = (AudioTraceLock){begin, sceKernelGetSystemTimeWide(), frame};
}

void vita_audio_unlock(void)
{
    if (!atomic_load_explicit(&trace_audio, memory_order_relaxed)) {
        sceKernelUnlockMutex(mutex, 1);
        return;
    }
    const AudioTraceLock lock = trace_held;
    const uint64_t end = lock.begin ? sceKernelGetSystemTimeWide() : 0;
    trace_held = (AudioTraceLock){0};
    sceKernelUnlockMutex(mutex, 1);
    if (end) record_audio_lock(lock, end);
}

void vita_audio_wake(void) { sceKernelSignalSema(wake, 1); }

void vita_audio_films_only(bool on)
{
    if (!vita_audio_available()) return;
    vita_audio_lock();
    films_only = on;
    vita_audio_unlock();
    vita_audio_wake();  // the mixer sleeps when nothing was mixed; a voice the game has started meanwhile would stay silent
}

void vita_audio_keep(void) { kept = true; }

void vita_audio_drop_buffer(VitaAudioBuffer *buffer)
{
    if (buffer && --buffer->refs == 0) free(buffer);
}

void vita_audio_clear_stream_event(void)
{
    atomic_store_explicit(&stream_event, false, memory_order_relaxed);
}

bool vita_audio_take_stream_event(void)
{
    return atomic_exchange_explicit(&stream_event, false, memory_order_acquire);
}

void vita_audio_report(FILE *log, unsigned frame)
{
    fprintf(log, "audio_cores frame=%u mixer_id=%u mixer_affinity=0x%x mixer_seen=0x%x"
        " music_id=%u music_affinity=0x%x music_seen=0x%x\n", frame,
        atomic_load_explicit(&mixer_id, memory_order_relaxed), atomic_load_explicit(&mixer_affinity, memory_order_relaxed),
        atomic_load_explicit(&mixer_cores, memory_order_relaxed), atomic_load_explicit(&music_id, memory_order_relaxed),
        atomic_load_explicit(&music_affinity, memory_order_relaxed), atomic_load_explicit(&music_cores, memory_order_relaxed));
    fprintf(log, "vita_audio frame=%u blocks=%u stream_blocks=%u max_voices=%u peak=%u output_error=%d native_refills=%u music_errors=%u async_voices_mixed=%u\n",
        frame, atomic_load_explicit(&output_blocks, memory_order_relaxed),
        atomic_load_explicit(&stream_blocks, memory_order_relaxed), atomic_load_explicit(&max_voices, memory_order_relaxed),
        atomic_load_explicit(&mixed_peak, memory_order_relaxed), atomic_load_explicit(&output_error, memory_order_relaxed),
        atomic_load_explicit(&native_refills, memory_order_relaxed), atomic_load_explicit(&music_errors, memory_order_relaxed),
        atomic_load_explicit(&async_voices_mixed, memory_order_relaxed));
}

void vita_audio_close(FILE *log)
{
    if (worker >= 0) {
        atomic_store_explicit(&stopping, true, memory_order_relaxed);
        vita_audio_wake();
        sceKernelWaitThreadEnd(worker, NULL, NULL);
        sceKernelDeleteThread(worker);
        __atomic_store_n(&worker, -1, __ATOMIC_RELAXED);
        vita_audio_report(log, 0);
        if (measure_timing) {
            fprintf(log, "audio_timing submissions=%u intervals=%u over_12500=%u after_output_over_10667=%u"
                " longest_us=%" PRIu64 " sum_us=%" PRIu64 " max_mix_us=%" PRIu64
                " max_lock_us=%" PRIu64 " max_output_us=%" PRIu64 "\n",
                timing.submissions, timing.intervals, timing.late, timing.productive_late, timing.longest,
                timing.gap_sum, timing.max_mix, timing.max_lock, timing.max_output);
        }
    }
    stop_prefetch(log);
    // The game has already joined the voice worker. No producer can still
    // write to an event slot after both remaining audio workers have joined.
    report_audio_trace(log);
    if (music.voice) vita_audio_release_music(music.voice);
    if (port >= 0) sceAudioOutReleasePort(port);
    port = -1;
    if (kept) return;  // the process ends now
    if (wake >= 0) sceKernelDeleteSema(wake);
    if (mutex >= 0) sceKernelDeleteMutex(mutex);
    wake = mutex = -1;
    for (unsigned i = 0; i < VITA_AUDIO_VOICES; ++i) {
        vita_audio_drop_buffer(vita_audio_voices[i].buffer);
        vita_audio_voices[i] = (VitaAudioVoice){0};
    }
}

bool vita_audio_open(FILE *log)
{
    port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, BLOCK, VITA_AUDIO_RATE, SCE_AUDIO_OUT_MODE_STEREO);
    wake = port < 0 ? port : sceKernelCreateSema("RacerAudioWake", 0, 0, 1, NULL);
    mutex = wake < 0 ? wake : sceKernelCreateMutex("RacerAudioState", 0, 0, NULL);
    worker = mutex < 0 ? mutex : sceKernelCreateThread("RacerAudio", mix_worker, 0x10000100, 0x4000, 0,
        SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT, NULL);
    thread_load_note("RacerAudio", worker);
    const int status = worker < 0 ? worker : sceKernelStartThread(worker, 0, NULL);
    fprintf(log, "vita_audio_open port=%d worker_status=%d\n", port, status);
    if (status < 0) {
        if (worker >= 0) sceKernelDeleteThread(worker);
        worker = -1;
        vita_audio_close(log);
    } else {
        start_prefetch(log);
    }
    return status >= 0;
}
