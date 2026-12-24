// Streaming decoder for LucasArts SMUSH films (.znm = gzip, .snm = plain), limited to what Star Wars Episode I Racer uses:
// SANM container, video codec "Bl16" (Blocky16, RGB565), sound "Wave" (VIMA, 16 bits). No recursion, no global state; memory is
// requested in smush_open only.
#ifndef SMUSH_H
#define SMUSH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Limits for the header data
#define SMUSH_MAX_WIDTH 640u
#define SMUSH_MAX_HEIGHT 480u
#define SMUSH_MAX_FRAME_BYTES (1024u * 1024u)
#define SMUSH_MAX_AUDIO_FRAMES 75000u // per picture; the game's films need 73500

typedef struct smush_decoder smush_decoder;

// Reads up to `size` bytes. Returns the number of bytes, 0 at the end of the file, < 0 after an error.
typedef long (*smush_read_fn)(void *user, void *buffer, size_t size);

typedef enum {
    SMUSH_OK = 0,
    SMUSH_END, // regular end of the film
    SMUSH_ERROR_ARGUMENT,
    SMUSH_ERROR_MEMORY,
    SMUSH_ERROR_READ, // read error, or the file ends inside a block
    SMUSH_ERROR_GZIP, // damaged gzip or deflate data
    SMUSH_ERROR_FORMAT, // no SMUSH film, or impossible header data
} smush_status;

typedef struct {
    uint32_t width, height;
    uint32_t frame_count;
    uint32_t frame_time_us; // 66667 = 15 pictures per second
    uint32_t audio_rate; // 0 = no sound
    uint32_t audio_channels; // 1 or 2
    uint64_t audio_frames; // by the header; 0 = unknown
    size_t memory_bytes;
} smush_info;

typedef struct {
    const uint16_t *pixels; // RGB565, rows of `width` pixels; valid until the next call
    uint32_t width, height;
    uint32_t index; // 0, 1, 2, ...
    uint64_t time_us; // from the start of the film
    bool changed; // false: the same picture as after the last call
    const int16_t *audio; // interleaved channels; valid until the next call
    uint32_t audio_frames; // samples per channel, 0 = no sound in this picture
} smush_frame;

// Damage the decoder has bridged
typedef struct {
    uint32_t bad_video_chunks;
    uint32_t bad_audio_chunks;
    uint32_t edge_vectors; // motion vector points out of the picture (11 times in the undamaged films too)
    uint32_t lost_sync; // difference picture without the one before it
} smush_damage;

smush_decoder *smush_open(smush_read_fn read, void *user, smush_info *info, smush_status *status);
// SMUSH_OK: `frame` is filled. SMUSH_END or an error: there are no more pictures.
smush_status smush_next_frame(smush_decoder *decoder, smush_frame *frame);
smush_damage smush_get_damage(const smush_decoder *decoder);
void smush_close(smush_decoder *decoder);

#endif
