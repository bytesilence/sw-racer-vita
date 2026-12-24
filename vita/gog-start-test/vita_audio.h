#ifndef VITA_GOG_AUDIO_H
#define VITA_GOG_AUDIO_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

enum { VITA_AUDIO_VOICES = 192, VITA_AUDIO_RATE = 48000 };

typedef struct {
    unsigned refs, bytes;
    bool pending, failed, async_unmixed;
    _Alignas(4) int16_t samples[];
} VitaAudioBuffer;

typedef struct {
    VitaAudioBuffer *buffer;
    uint32_t position, fraction, step;
    unsigned rate, channels, refs, render_mode;
    bool playing, loop, streaming, spatial;
    float pitch, gain, pan_left, pan_right, distance_scale, min_distance, max_distance;
    float location[3];
    int previous_left, previous_right;
} VitaAudioVoice;

// Guest controls and mixer share this state under the audio mutex.
extern VitaAudioVoice vita_audio_voices[VITA_AUDIO_VOICES];
extern float vita_audio_master, vita_audio_listener[3], vita_audio_right[3], vita_audio_distance_scale;

void vita_audio_measure(void);
// Enable before the audio workers start. Begin/end run on the game thread.
void vita_audio_trace_enable(void);
void vita_audio_trace_begin(unsigned render_frame);
void vita_audio_trace_end(void);
bool vita_audio_open(FILE *log);
bool vita_audio_available(void);
void vita_audio_lock(void);
void vita_audio_unlock(void);
void vita_audio_wake(void);
void vita_audio_drop_buffer(VitaAudioBuffer *buffer);
bool vita_audio_bind_music(VitaAudioVoice *voice, const char *path);
void vita_audio_release_music(VitaAudioVoice *voice);
void vita_audio_start_music(VitaAudioVoice *voice, bool file_loop);
void vita_audio_reset_music(VitaAudioVoice *voice);
void vita_audio_clear_stream_event(void);
bool vita_audio_take_stream_event(void);
void vita_audio_report(FILE *log, unsigned frame);
void vita_audio_close(FILE *log);

#endif
