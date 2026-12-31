#include "movie_player.h"

#include "vita_audio.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

enum {
    POLL_US = 4000,
    PAUSE_US = 1000000,       // a longer step of the clock is standby, not a slow picture
    SOUND_STALL_US = 200000,  // without progress for this long the sound no longer leads the clock
    SOUND_DRIFT_US = 100000,
    MOST_DROPPED = 3,         // late pictures left out in a row
    RELEASE_US = 2000000,
    BLACK_PICTURES = 3,       // as many as there are display buffers
    // The first sound block of a film holds 73500 samples, 3.3 s more than its picture needs. Every later one fits its picture.
    RING_FRAMES = 96000,
    RING_LEAD = 1024,
};

typedef struct {
    VitaAudioVoice *voice;
    uint32_t position, stall_us;
    uint64_t written, played, start_us; // start_us: film time of the first sample
    unsigned gaps;
    bool started, muted, beside_game, playing[VITA_AUDIO_VOICES];
} MovieSound;

typedef struct {
    const MoviePlatform *platform;
    smush_info info;
    MovieSound sound;
    uint64_t base, last_step; // film time = now - base
    uint32_t held;
    unsigned resyncs, pauses;
    bool skip;
} Movie;

// Films on the game thread: the game stands still, so no one else starts or stops a voice. All others wait where they are: the film has its
// own music, and the streams of the game are not refilled meanwhile.
static void pause_game_sound(MovieSound *sound)
{
    if (!vita_audio_available()) return;
    vita_audio_lock();
    for (unsigned i = 0; i < VITA_AUDIO_VOICES; ++i) {
        sound->playing[i] = vita_audio_voices[i].playing;
        vita_audio_voices[i].playing = false;
    }
    vita_audio_unlock();
    sound->muted = true;
}

static void resume_game_sound(const MovieSound *sound)
{
    if (!sound->muted) return;
    vita_audio_lock();
    for (unsigned i = 0; i < VITA_AUDIO_VOICES; ++i) {
        if (sound->playing[i]) vita_audio_voices[i].playing = true;
    }
    vita_audio_unlock();
    vita_audio_wake();
}

static void open_sound(MovieSound *sound, const smush_info *info, float gain)
{
    if (!(sound->muted || (sound->beside_game && vita_audio_available())) || !info->audio_rate) return;
    const size_t bytes = (size_t)RING_FRAMES * info->audio_channels * sizeof(int16_t);
    VitaAudioBuffer *ring = calloc(1, sizeof(*ring) + bytes);
    if (!ring) return;
    vita_audio_lock();
    for (unsigned i = 0; i < VITA_AUDIO_VOICES && !sound->voice; ++i) {
        if (!vita_audio_voices[i].refs) sound->voice = &vita_audio_voices[i];
    }
    if (sound->voice) {
        ring->refs = 1;
        ring->bytes = (unsigned)bytes;
        *sound->voice = (VitaAudioVoice){.buffer = ring, .refs = 1, .rate = info->audio_rate, .channels = info->audio_channels,
            .step = (uint32_t)(((uint64_t)info->audio_rate << 16) / VITA_AUDIO_RATE), .loop = true, .pitch = 1, .gain = gain,
            .pan_left = 1, .pan_right = 1, .distance_scale = 1, .min_distance = 1, .max_distance = 10000,
            .film = sound->beside_game};
    } else {
        free(ring);
    }
    vita_audio_unlock();
}

// Counts what the mixer has played and clears it, so that a late film gives silence and no repetition. Audio mutex held.
static bool follow_sound(MovieSound *sound)
{
    const VitaAudioVoice *voice = sound->voice;
    const uint32_t passed = (voice->position + RING_FRAMES - sound->position) % RING_FRAMES;
    const uint32_t first = passed < RING_FRAMES - sound->position ? passed : RING_FRAMES - sound->position;
    const size_t frame = voice->channels * sizeof(int16_t);
    memset(voice->buffer->samples + (size_t)sound->position * voice->channels, 0, first * frame);
    memset(voice->buffer->samples, 0, (passed - first) * frame);
    sound->position = voice->position;
    sound->played += passed;
    return passed != 0;
}

static void write_sound(Movie *movie, const smush_frame *frame)
{
    MovieSound *sound = &movie->sound;
    VitaAudioVoice *voice = sound->voice;
    if (!voice) return;
    vita_audio_lock();
    follow_sound(sound);
    if (sound->played > sound->written) {
        // The film fell behind its sound. The silence moves the clock back too: what follows fits its pictures again.
        ++sound->gaps;
        sound->start_us -= (sound->played + RING_LEAD - sound->written) * 1000000 / movie->info.audio_rate;
        sound->written = sound->played + RING_LEAD;
    }
    const uint64_t room = RING_FRAMES - (sound->written - sound->played);
    uint32_t count = frame->audio_frames;
    if (count > room) {
        ++sound->gaps;
        count = (uint32_t)room;
    }
    const uint32_t start = (uint32_t)(sound->written % RING_FRAMES);
    const uint32_t first = count < RING_FRAMES - start ? count : RING_FRAMES - start;
    const size_t bytes = voice->channels * sizeof(int16_t);
    memcpy(voice->buffer->samples + (size_t)start * voice->channels, frame->audio, first * bytes);
    memcpy(voice->buffer->samples, frame->audio + (size_t)first * voice->channels, (count - first) * bytes);
    sound->written += count;
    if (!sound->started) {
        sound->started = voice->playing = true;
        sound->start_us = frame->time_us;
    }
    vita_audio_unlock();
    vita_audio_wake();
}

static void close_sound(Movie *movie)
{
    MovieSound *sound = &movie->sound;
    if (!sound->voice) return;
    if (sound->started) {
        // The mixer glides to the new gain within one block: no click.
        vita_audio_lock();
        sound->voice->gain = 0;
        vita_audio_unlock();
        movie->platform->wait(25000);
    }
    vita_audio_lock();
    vita_audio_drop_buffer(sound->voice->buffer);
    *sound->voice = (VitaAudioVoice){0};
    vita_audio_unlock();
}

static bool stopped(const Movie *movie) { return movie->platform->stopped && movie->platform->stopped(); }

// One look at clock, sound and buttons. The sound leads the clock, because the mixer cannot be slowed down.
static uint64_t film_time(Movie *movie)
{
    if (stopped(movie)) {
        movie->skip = true;
        return movie->last_step - movie->base;
    }
    const uint64_t now = movie->platform->now();
    const uint64_t step = now - movie->last_step;
    MovieSound *sound = &movie->sound;
    movie->last_step = now;
    if (step >= PAUSE_US) {
        movie->base += step;
        ++movie->pauses;
    }
    if (sound->started) {
        vita_audio_lock();
        const bool advanced = follow_sound(sound);
        vita_audio_unlock();
        if (advanced) sound->stall_us = 0;
        else if (step < PAUSE_US) sound->stall_us += (uint32_t)step;
        const uint64_t heard = sound->start_us + sound->played * 1000000 / movie->info.audio_rate;
        const int64_t drift = (int64_t)(now - movie->base - heard);
        if (sound->stall_us < SOUND_STALL_US && (drift > SOUND_DRIFT_US || drift < -SOUND_DRIFT_US)) {
            movie->base += (uint64_t)drift;
            ++movie->resyncs;
        }
    }
    const uint32_t buttons = movie->platform->buttons();
    movie->skip |= (buttons & ~movie->held) != 0;
    movie->held = buttons;
    return now - movie->base;
}

static uint64_t wait_until(Movie *movie, uint64_t due)
{
    for (;;) {
        const uint64_t time = film_time(movie);
        // After a correction by the sound the film time can lie before its start for a moment.
        const int64_t left = (int64_t)(due - time);
        if (left <= 0 || movie->skip) return time;
        movie->platform->wait(left < POLL_US ? (uint32_t)left : POLL_US);
    }
}

static MovieEnd play_pictures(Movie *movie, smush_decoder *decoder, MovieReport *report)
{
    const MoviePlatform *platform = movie->platform;
    unsigned in_row = 0;
    bool waiting = false; // a picture that was left out
    for (;;) {
        smush_frame frame;
        const uint64_t began = platform->now();
        report->status = smush_next_frame(decoder, &frame);
        const uint64_t decode = platform->now() - began;
        if (report->status == SMUSH_END) {
            wait_until(movie, (uint64_t)report->frames * movie->info.frame_time_us);
            return movie->skip ? MOVIE_SKIPPED : MOVIE_FINISHED;
        }
        if (report->status != SMUSH_OK) return MOVIE_DAMAGED;
        report->decode_us += decode;
        if (decode > report->decode_max_us) report->decode_max_us = decode;
        if (report->frames++ == 0) movie->base = movie->last_step = platform->now();
        const uint64_t time = wait_until(movie, frame.time_us);
        if (movie->skip) return MOVIE_SKIPPED;
        if (frame.audio_frames) write_sound(movie, &frame);
        waiting |= frame.changed;
        if (!waiting) continue;
        // Every picture builds on the one before: a late film decodes all and shows fewer.
        if ((int64_t)(time - frame.time_us) >= (int64_t)movie->info.frame_time_us && in_row < MOST_DROPPED) {
            ++in_row;
            ++report->dropped;
            continue;
        }
        if (!platform->show(frame.pixels, frame.width, frame.height)) return MOVIE_NO_PICTURE;
        ++report->shown;
        in_row = 0;
        waiting = false;
    }
}

static void show_black(const MoviePlatform *platform)
{
    static const uint16_t black[8 * 8];
    for (unsigned i = 0; i < BLACK_PICTURES; ++i) platform->show(black, 8, 8);
}

MovieReport movie_play(const MoviePlatform *platform, smush_read_fn read, void *file, float gain)
{
    MovieReport report = {.end = MOVIE_NOT_OPENED};
    const uint64_t began = platform->now();
    Movie *movie = calloc(1, sizeof(*movie));
    if (!movie) {
        report.status = SMUSH_ERROR_MEMORY;
        return report;
    }
    // Cross is often still down from the choice before the film. Only a new press skips.
    *movie = (Movie){.platform = platform, .held = platform->buttons(), .sound.beside_game = platform->beside_game};
    if (!platform->beside_game) pause_game_sound(&movie->sound);
    smush_decoder *decoder = smush_open(read, file, &movie->info, &report.status);
    if (decoder) {
        report.total = movie->info.frame_count;
        open_sound(&movie->sound, &movie->info, gain);
        report.sound = movie->sound.voice != NULL;
        report.memory = movie->info.memory_bytes
            + (report.sound ? (size_t)RING_FRAMES * movie->info.audio_channels * sizeof(int16_t) : 0);
        show_black(platform);
        report.end = play_pictures(movie, decoder, &report);
        show_black(platform);
        close_sound(movie);
        smush_close(decoder);
        if (report.end == MOVIE_SKIPPED) {
            const uint64_t released = platform->now() + RELEASE_US;
            while (!stopped(movie) && platform->buttons() && platform->now() < released) platform->wait(POLL_US);
        }
    }
    if (report.end != MOVIE_FINISHED && stopped(movie)) report.end = MOVIE_STOPPED;  // the file is not to blame
    resume_game_sound(&movie->sound);
    report.sound_gaps = movie->sound.gaps;
    report.resyncs = movie->resyncs;
    report.pauses = movie->pauses;
    report.duration_us = platform->now() - began;
    free(movie);
    return report;
}

#ifdef __vita__
#include "gog_start.h"

#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

static bool enabled;
static float volume = 1;
static VitaGraphics *screen;
static FILE *report_log;

void movie_player_configure(FILE *log)
{
    // Both markers hold for one start, also when the other one decides.
    const bool on = sceIoRemove("ux0:/data/SW_RACER/movies-on.txt") >= 0;
    const bool off = sceIoRemove("ux0:/data/SW_RACER/movies-off.txt") >= 0;
    enabled = !off && (on || !gog_isolated_saves);
    fprintf(log, "movies=%u\n", (unsigned)enabled);
}

bool movie_player_enabled(void) { return enabled; }

void movie_player_volume(uint32_t level)
{
    if (level < 128) volume = (float)level / 127;
}

static uint64_t vita_now(void) { return sceKernelGetSystemTimeWide(); }
static void vita_wait(uint32_t microseconds) { sceKernelDelayThread(microseconds); }

static bool vita_show(const uint16_t *pixels, unsigned width, unsigned height)
{
    return vita_graphics_present(screen, report_log, pixels, width, height);
}

uint32_t movie_player_buttons(void)
{
    SceCtrlData pad;
    return sceCtrlPeekBufferPositive(0, &pad, 1) > 0 ? pad.buttons & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_START) : 0;
}

static long vita_read(void *file, void *buffer, size_t size)
{
    return sceIoRead(*(const SceUID *)file, buffer, size);
}

int movie_player_file(const char *root, const char *name)
{
    char path[256];
    const int length = snprintf(path, sizeof(path), "%s/data/anims/%s", root, name);
    return length > 0 && (size_t)length < sizeof(path) ? sceIoOpen(path, SCE_O_RDONLY, 0) : -1;
}

void movie_player_report(FILE *log, const char *name, const MovieReport *report, float gain)
{
    static const char *const ends[] = {"finished", "skipped", "not_opened", "damaged", "no_picture", "stopped"};
    static const char *const states[] = {"ok", "end", "argument", "memory", "read", "gzip", "format"};
    const MovieReport r = *report;
    if (r.end == MOVIE_NOT_OPENED) {
        fprintf(log, "movie_skipped=%s name=%s\n", states[r.status], name);
        return;
    }
    fprintf(log, "movie name=%s end=%s state=%s frames=%u/%u shown=%u dropped=%u decode_us=%" PRIu64 " decode_max_us=%" PRIu64
        " sound=%u volume=%.2f sound_gaps=%u resyncs=%u pauses=%u memory=%u duration_ms=%" PRIu64 "\n",
        name, ends[r.end], states[r.status], r.frames, r.total, r.shown, r.dropped, r.frames ? r.decode_us / r.frames : 0,
        r.decode_max_us, (unsigned)r.sound, (double)gain, r.sound_gaps, r.resyncs, r.pauses, (unsigned)r.memory,
        r.duration_us / 1000);
}

bool movie_player_play(VitaGraphics *graphics, FILE *log, const char *root, const char *name)
{
    static const MoviePlatform platform = {.now = vita_now, .wait = vita_wait, .show = vita_show, .buttons = movie_player_buttons};
    if (!enabled) {
        fprintf(log, "movie_skipped=off name=%s\n", name);
        return false;
    }
    SceUID file = movie_player_file(root, name);
    if (file < 0) {
        fprintf(log, "movie_skipped=file name=%s status=0x%08x\n", name, (unsigned)file);
        return false;
    }
    screen = graphics;
    report_log = log;
    const MovieReport r = movie_play(&platform, vita_read, &file, volume);
    sceIoClose(file);
    movie_player_report(log, name, &r, volume);
    return r.end != MOVIE_NOT_OPENED;
}
#endif
