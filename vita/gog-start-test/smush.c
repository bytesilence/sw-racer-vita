// 10.27: decoder for the game's films. It gives the same pictures and samples as the game's own Smush.dll for all 12 files.
// The code is written from scratch. The number tables (motion vectors, glyph points, VIMA steps, step adjustments) come from
// the player's own Smush.dll: generate_smush_tables.py writes them to smush_tables.h at build time (23 December 2026).
#include "smush.h"
#include "smush_tables.h"

#include <stdlib.h>
#include <string.h>

// Inflate (RFC 1951) as a pull stream inside a gzip frame (RFC 1952)
#define INPUT_BYTES 32768u
#define WINDOW_BYTES 32768u
#define FAST_BITS 10u
#define MAX_CODE_BITS 15u

typedef struct {
    // Direct table: (symbol << 4) | length, 0 = long or invalid code.
    uint16_t fast[1u << FAST_BITS];
    uint16_t count[MAX_CODE_BITS + 1u];
    uint16_t symbols[288];
} huffman;

typedef enum { STREAM_RAW, STREAM_BLOCK_HEADER, STREAM_STORED, STREAM_CODES, STREAM_DONE } stream_state;

typedef struct {
    smush_read_fn read;
    void *user;
    uint32_t input_position, input_size;
    uint32_t bits, bit_count;
    uint32_t window_position, window_filled;
    uint32_t match_left, match_distance;
    uint32_t stored_left;
    stream_state state;
    bool last_block, input_ended, read_failed, corrupt;
    huffman literals, distances;
    uint8_t input[INPUT_BYTES];
    uint8_t window[WINDOW_BYTES];
} byte_stream;

static bool stream_fill(byte_stream *s)
{
    if (s->input_position < s->input_size) return true;
    if (s->input_ended) return false;
    long count = s->read(s->user, s->input, INPUT_BYTES);
    if (count <= 0 || (unsigned long)count > INPUT_BYTES) {
        s->input_ended = true;
        s->read_failed = count != 0;
        return false;
    }
    s->input_position = 0;
    s->input_size = (uint32_t)count;
    return true;
}

// Fills up to at least `count` bits as far as the file reaches (count <= 24).
static void need_bits(byte_stream *s, uint32_t count)
{
    while (s->bit_count < count && stream_fill(s))
{
        s->bits |= (uint32_t)s->input[s->input_position++] << s->bit_count;
        s->bit_count += 8;
    }
}

static uint32_t take_bits(byte_stream *s, uint32_t count)
{
    if (count == 0) return 0;
    need_bits(s, count);
    if (s->bit_count < count) {
        s->corrupt = true;
        return 0;
    }
    uint32_t value = s->bits & ((1u << count) - 1u);
    s->bits >>= count;
    s->bit_count -= count;
    return value;
}

static bool huffman_build(huffman *h, const uint8_t *lengths, uint32_t symbol_count)
{
    uint16_t offsets[MAX_CODE_BITS + 2u];
    uint32_t codes[MAX_CODE_BITS + 1u];
    memset(h->count, 0, sizeof h->count);
    memset(h->fast, 0, sizeof h->fast);
    for (uint32_t i = 0; i < symbol_count; i++) h->count[lengths[i]]++;
    h->count[0] = 0;
    int32_t free_codes = 1;
    uint32_t code = 0;
    offsets[1] = 0;
    for (uint32_t length = 1; length <= MAX_CODE_BITS; length++) {
        free_codes = free_codes * 2 - h->count[length];
        if (free_codes < 0) return false; // oversubscribed code
        code = (code + h->count[length - 1]) << 1;
        codes[length] = code;
        offsets[length + 1] = (uint16_t)(offsets[length] + h->count[length]);
    }
    for (uint32_t i = 0; i < symbol_count; i++) {
        uint32_t length = lengths[i];
        if (length == 0) continue;
        h->symbols[offsets[length]++] = (uint16_t)i;
        uint32_t value = codes[length]++;
        if (length > FAST_BITS) continue;
        uint32_t reversed = 0;
        for (uint32_t bit = 0; bit < length; bit++) reversed |= ((value >> bit) & 1u) << (length - 1u - bit);
        for (; reversed < (1u << FAST_BITS); reversed += 1u << length) {
            h->fast[reversed] = (uint16_t)(i << 4 | length);
        }
    }
    return true;
}

// Finds the symbol at the start of `bits` (15 valid bits at least). Length 0: invalid code.
static inline uint32_t huffman_lookup(const huffman *h, uint32_t bits, uint32_t *code_length)
{
    uint32_t entry = h->fast[bits & ((1u << FAST_BITS) - 1u)];
    if (entry != 0) {
        *code_length = entry & 15u;
        return entry >> 4;
    }
    // Long codes bit by bit: canonical codes of one length follow each other without gaps.
    uint32_t code = 0, first = 0, index = 0;
    for (uint32_t length = 1; length <= MAX_CODE_BITS; length++, bits >>= 1) {
        uint32_t count = h->count[length];
        code |= bits & 1u;
        if (code - first < count) {
            *code_length = length;
            return h->symbols[index + code - first];
        }
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    *code_length = 0;
    return 0;
}

static int32_t huffman_decode(byte_stream *s, const huffman *h)
{
    uint32_t length;
    need_bits(s, MAX_CODE_BITS);
    uint32_t symbol = huffman_lookup(h, s->bits, &length);
    if (length == 0 || length > s->bit_count) {
        s->corrupt = true;
        return -1;
    }
    s->bits >>= length;
    s->bit_count -= length;
    return (int32_t)symbol;
}

static void stream_block_header(byte_stream *s)
{
    static const uint8_t length_order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t lengths[320];
    if (s->last_block) {
        s->state = STREAM_DONE;
        return;
    }
    s->last_block = take_bits(s, 1) != 0;
    uint32_t type = take_bits(s, 2);
    if (s->corrupt) return;
    if (type == 0) {
        take_bits(s, s->bit_count & 7u);
        uint32_t size = take_bits(s, 16);
        uint32_t check = take_bits(s, 16);
        if (s->corrupt || (size ^ check) != 0xffffu) {
            s->corrupt = true;
            return;
        }
        s->stored_left = size;
        s->state = STREAM_STORED;
        return;
    }
    uint32_t literal_count = 288, distance_count = 30;
    if (type == 1) {
        for (uint32_t i = 0; i < 288; i++) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        memset(lengths + 288, 5, 30);
    } else if (type == 2) {
        literal_count = take_bits(s, 5) + 257u;
        distance_count = take_bits(s, 5) + 1u;
        uint32_t code_count = take_bits(s, 4) + 4u;
        if (s->corrupt || literal_count > 286 || distance_count > 30) {
            s->corrupt = true;
            return;
        }
        memset(lengths, 0, 19);
        for (uint32_t i = 0; i < code_count; i++) lengths[length_order[i]] = (uint8_t)take_bits(s, 3);
        if (s->corrupt || !huffman_build(&s->literals, lengths, 19)) {
            s->corrupt = true;
            return;
        }
        uint32_t total = literal_count + distance_count;
        for (uint32_t i = 0; i < total;) {
            int32_t symbol = huffman_decode(s, &s->literals);
            if (symbol < 0) return;
            if (symbol < 16) {
                lengths[i++] = (uint8_t)symbol;
                continue;
            }
            uint8_t value = 0;
            uint32_t repeat;
            if (symbol == 16) {
                if (i == 0) {
                    s->corrupt = true;
                    return;
                }
                value = lengths[i - 1];
                repeat = 3u + take_bits(s, 2);
            } else {
                repeat = symbol == 17 ? 3u + take_bits(s, 3) : 11u + take_bits(s, 7);
            }
            if (s->corrupt || repeat > total - i) {
                s->corrupt = true;
                return;
            }
            memset(lengths + i, value, repeat);
            i += repeat;
        }
    } else {
        s->corrupt = true;
        return;
    }
    if (!huffman_build(&s->literals, lengths, literal_count)
        || !huffman_build(&s->distances, lengths + literal_count, distance_count)) {
        s->corrupt = true;
        return;
    }
    s->state = STREAM_CODES;
}

// Keeps finished bytes in the window for later matches.
static void stream_emit(byte_stream *s, const uint8_t *data, uint32_t size)
{
    while (size != 0)
{
        uint32_t part = WINDOW_BYTES - s->window_position;
        if (part > size) part = size;
        memcpy(s->window + s->window_position, data, part);
        s->window_position = (s->window_position + part) & (WINDOW_BYTES - 1u);
        s->window_filled = s->window_filled + part > WINDOW_BYTES ? WINDOW_BYTES : s->window_filled + part;
        data += part;
        size -= part;
    }
}

static const uint16_t length_base[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t length_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
    2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t distance_base[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};

// Fast path while input (8 bytes) and target (258 bytes) are enough for a whole step. stream_read does the rest one by one.
static size_t stream_codes_fast(byte_stream *s, uint8_t *target, size_t size)
{
    const uint8_t *in = s->input + s->input_position, *in_end = s->input + s->input_size;
    uint8_t *out = target, *window = s->window;
    uint32_t bits = s->bits, count = s->bit_count, position = s->window_position;
#define REFILL()                                                  \
    do {                                                          \
        if (count < 16u) {                                        \
            bits |= ((uint32_t)in[0] | (uint32_t)in[1] << 8) << count; \
            in += 2;                                              \
            count += 16u;                                         \
        }                                                         \
    } while (0)
#define DROP(n) (bits >>= (n), count -= (n))
    while (in_end - in >= 8 && size - (size_t)(out - target) >= 258u) {
        uint32_t length;
        REFILL();
        uint32_t symbol = huffman_lookup(&s->literals, bits, &length);
        DROP(length);
        if (symbol < 256 && length != 0) {
            window[position] = (uint8_t)symbol;
            position = (position + 1u) & (WINDOW_BYTES - 1u);
            *out++ = (uint8_t)symbol;
            continue;
        }
        if (symbol == 256) {
            s->state = STREAM_BLOCK_HEADER;
            break;
        }
        if (length == 0 || symbol > 285) {
            s->corrupt = true;
            break;
        }
        symbol -= 257u;
        REFILL();
        uint32_t extra = length_extra[symbol];
        uint32_t left = length_base[symbol] + (bits & ((1u << extra) - 1u));
        DROP(extra);
        REFILL();
        symbol = huffman_lookup(&s->distances, bits, &length);
        DROP(length);
        if (length == 0 || symbol > 29) {
            s->corrupt = true;
            break;
        }
        REFILL();
        extra = symbol < 4 ? 0u : (symbol >> 1) - 1u;
        uint32_t distance = distance_base[symbol] + (bits & ((1u << extra) - 1u));
        DROP(extra);
        if (distance > WINDOW_BYTES || distance > s->window_filled + (size_t)(out - target)) {
            s->corrupt = true;
            break;
        }
        uint32_t source = position - distance;
        while (left-- != 0) {
            uint8_t value = window[source++ & (WINDOW_BYTES - 1u)];
            window[position] = value;
            position = (position + 1u) & (WINDOW_BYTES - 1u);
            *out++ = value;
        }
    }
#undef REFILL
#undef DROP
    size_t done = (size_t)(out - target);
    s->input_position = (uint32_t)(in - s->input);
    s->bits = bits;
    s->bit_count = count;
    s->window_position = position;
    s->window_filled = done > WINDOW_BYTES - s->window_filled ? WINDOW_BYTES : s->window_filled + (uint32_t)done;
    return done;
}

// Returns the number of bytes; fewer than `size` only at the end or after an error.
static size_t stream_read(byte_stream *s, uint8_t *target, size_t size)
{
    size_t done = 0;
    while (done < size && !s->corrupt) {
        size_t space = size - done;
        if (s->state == STREAM_RAW || s->state == STREAM_STORED) {
            if (s->state == STREAM_STORED && s->stored_left == 0) {
                s->state = STREAM_BLOCK_HEADER;
                continue;
            }
            if (s->state == STREAM_STORED && s->bit_count != 0) {
                // The bit buffer holds whole bytes only here.
                target[done] = (uint8_t)take_bits(s, 8);
                stream_emit(s, target + done, 1);
                s->stored_left--;
                done++;
                continue;
            }
            if (!stream_fill(s)) {
                s->corrupt = s->state == STREAM_STORED;
                break;
            }
            size_t part = s->input_size - s->input_position;
            if (part > space) part = space;
            if (s->state == STREAM_STORED && part > s->stored_left) part = s->stored_left;
            memcpy(target + done, s->input + s->input_position, part);
            s->input_position += (uint32_t)part;
            if (s->state == STREAM_STORED) {
                stream_emit(s, target + done, (uint32_t)part);
                s->stored_left -= (uint32_t)part;
            }
            done += part;
        } else if (s->state == STREAM_BLOCK_HEADER) {
            stream_block_header(s);
        } else if (s->state == STREAM_CODES) {
            if (s->match_left == 0) {
                done += stream_codes_fast(s, target + done, size - done);
                if (s->state != STREAM_CODES || s->corrupt) continue;
            }
            uint32_t position = s->window_position;
            size_t start = done;
            while (done < size) {
                // Enough input again: back to the fast path
                if (done != start && s->match_left == 0 && s->input_size - s->input_position >= 8
                    && size - done >= 258) break;
                if (s->match_left != 0) {
                    uint32_t distance = s->match_distance;
                    uint32_t part = s->match_left;
                    if (part > size - done) part = (uint32_t)(size - done);
                    s->match_left -= part;
                    while (part-- != 0) {
                        uint8_t value = s->window[(position - distance) & (WINDOW_BYTES - 1u)];
                        s->window[position] = value;
                        position = (position + 1u) & (WINDOW_BYTES - 1u);
                        target[done++] = value;
                    }
                    continue;
                }
                int32_t symbol = huffman_decode(s, &s->literals);
                if (symbol < 0) break;
                if (symbol < 256) {
                    s->window[position] = (uint8_t)symbol;
                    position = (position + 1u) & (WINDOW_BYTES - 1u);
                    target[done++] = (uint8_t)symbol;
                    continue;
                }
                if (symbol == 256) {
                    s->state = STREAM_BLOCK_HEADER;
                    break;
                }
                symbol -= 257;
                if (symbol >= 29) {
                    s->corrupt = true;
                    break;
                }
                uint32_t length = length_base[symbol] + take_bits(s, length_extra[symbol]);
                symbol = huffman_decode(s, &s->distances);
                if (symbol < 0 || symbol >= 30) {
                    s->corrupt = true;
                    break;
                }
                uint32_t distance = distance_base[symbol] + take_bits(s, symbol < 4 ? 0u : (uint32_t)(symbol >> 1) - 1u);
                uint64_t available = (uint64_t)s->window_filled + (done - start);
                if (s->corrupt || distance > WINDOW_BYTES || distance > available) {
                    s->corrupt = true;
                    break;
                }
                s->match_left = length;
                s->match_distance = distance;
            }
            uint64_t filled = (uint64_t)s->window_filled + (done - start);
            s->window_filled = filled > WINDOW_BYTES ? WINDOW_BYTES : (uint32_t)filled;
            s->window_position = position;
        } else { // STREAM_DONE
            break;
        }
    }
    return done;
}

static bool stream_open(byte_stream *s, smush_read_fn read, void *user)
{
    memset(s, 0, offsetof(byte_stream, literals));
    s->read = read;
    s->user = user;
    s->state = STREAM_RAW;
    if (!stream_fill(s)) return false;
    if (s->input[0] != 0x1f) return true; // plain .snm
    s->state = STREAM_BLOCK_HEADER;
    uint32_t magic = take_bits(s, 16);
    uint32_t method = take_bits(s, 8);
    uint32_t flags = take_bits(s, 8);
    for (int i = 0; i < 6; i++) take_bits(s, 8); // time, compression hint, system
    if (s->corrupt || magic != 0x8b1fu || method != 8 || (flags & 0xe0u) != 0) return false;
    if (flags & 4u) {
        for (uint32_t size = take_bits(s, 16); size != 0 && !s->corrupt; size--) take_bits(s, 8);
    }
    for (uint32_t text = flags >> 3 & 3u; text != 0; text >>= 1) { // file name, comment
        if ((text & 1u) == 0) continue;
        while (take_bits(s, 8) != 0) {}
    }
    if (flags & 2u) take_bits(s, 16);
    return !s->corrupt;
}

// Decoder state
#define BL16_HEADER_BYTES 0x230u
#define STEP_COUNT 89u

struct smush_decoder {
    smush_info info;
    smush_damage damage;
    smush_status final_status;
    uint32_t frame_index;
    size_t pixel_count;

    // db0 is written, db1 and db2 hold older pictures. Only the pointers rotate.
    uint16_t *db0, *db1, *db2;
    uint16_t *pictures; // start of the allocated block
    const uint16_t *shown;
    int32_t last_sequence;
    int32_t vectors[0xf5];
    // Glyphs as bit masks, bit (y * side + x); set = first color.
    uint16_t glyph4[256];
    uint32_t glyph8[256][2];

    uint16_t vima_delta[STEP_COUNT][64];

    uint8_t *frame;
    size_t frame_capacity;
    int16_t *audio;
    uint32_t audio_frames;

    byte_stream stream;
};

static uint32_t read_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)(p[1] << 8 | p[0]);
}

#define TAG(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

// Sound: VIMA, an IMA ADPCM with 4 to 7 bits per sample
static const uint16_t vima_steps[STEP_COUNT] = SMUSH_VIMA_STEPS;

static uint32_t vima_code_bits(int32_t step)
{
    return step < 45 ? 4u : step < 59 ? 5u : step < 74 ? 6u : 7u;
}

static void vima_init(smush_decoder *d)
{
    for (uint32_t step = 0; step < STEP_COUNT; step++) {
        for (uint32_t code = 0; code < 64; code++) {
            uint32_t sum = 0;
            for (uint32_t bit = 0; bit < 6; bit++) {
                if (code & (32u >> bit)) sum += (uint32_t)vima_steps[step] >> bit;
            }
            if (code != 0) sum += (uint32_t)vima_steps[step] >> (vima_code_bits((int32_t)step) - 1u);
            d->vima_delta[step][code] = (uint16_t)sum;
        }
    }
}

typedef struct {
    const uint8_t *data, *end;
    uint32_t bits, count;
    bool overrun;
} bit_reader; // most significant bit first

static uint32_t msb_bits(bit_reader *r, uint32_t count)
{
    while (r->count < count)
{
        uint32_t next = 0;
        if (r->data < r->end) next = *r->data++;
        else r->overrun = true;
        r->bits = r->bits << 8 | next;
        r->count += 8;
    }
    r->count -= count;
    return r->bits >> r->count & ((1u << count) - 1u);
}

static bool vima_decode(const smush_decoder *d, const uint8_t *data, size_t size, uint32_t samples, uint32_t channels,
    int16_t *target)
{
    // Step adjustment by code width (4 to 7 bits) and magnitude.
    static const int8_t adapt4[8] = SMUSH_ADAPT4;
    static const int8_t adapt5[16] = SMUSH_ADAPT5;
    static const int8_t adapt6[32] = SMUSH_ADAPT6;
    static const int8_t adapt7[64] = SMUSH_ADAPT7;
    static const int8_t *const adapt[4] = {adapt4, adapt5, adapt6, adapt7};

    int32_t steps[2] = {0, 0}, values[2] = {0, 0};
    const uint8_t *end = data + size;
    if (size < 3) return false;
    uint32_t stored_channels = data[0] & 0x80u ? 2u : 1u;
    if (stored_channels != channels || size < stored_channels * 3u) return false;
    for (uint32_t c = 0; c < channels; c++, data += 3) {
        steps[c] = c == 0 && channels == 2 ? data[0] ^ 0xff : data[0];
        values[c] = (int16_t)(uint16_t)(data[1] << 8 | data[2]);
        if (steps[c] >= (int32_t)STEP_COUNT) return false;
    }
    // Both channels follow each other in one bit stream without alignment.
    bit_reader reader = {data, end, 0, 0, false};
    for (uint32_t c = 0; c < channels; c++) {
        int32_t step = steps[c], value = values[c];
        int16_t *out = target + c;
        for (uint32_t i = 0; i < samples; i++, out += channels) {
            uint32_t width = vima_code_bits(step);
            uint32_t sign = 1u << (width - 1u);
            uint32_t code = msb_bits(&reader, width);
            uint32_t magnitude = code & (sign - 1u);
            if (magnitude == sign - 1u) {
                value = (int16_t)(uint16_t)msb_bits(&reader, 16); // whole sample
            } else {
                int32_t delta = d->vima_delta[step][magnitude << (7u - width)];
                value += code & sign ? -delta : delta;
                if (value < -32768) value = -32768;
                if (value > 32767) value = 32767;
            }
            *out = (int16_t)value;
            step += adapt[width - 4u][magnitude];
            if (step < 0) step = 0;
            if (step >= (int32_t)STEP_COUNT) step = (int32_t)STEP_COUNT - 1;
        }
        if (reader.overrun) return false;
    }
    return true;
}

static void audio_chunk(smush_decoder *d, const uint8_t *data, size_t size)
{
    uint32_t channels = d->info.audio_channels;
    if (channels == 0 || size < 4) {
        d->damage.bad_audio_chunks++;
        return;
    }
    uint32_t samples = read_be32(data);
    size_t header = 4;
    if (samples & 0x80000000u) { // variant with a file number
        if (size < 12) {
            d->damage.bad_audio_chunks++;
            return;
        }
        samples = read_be32(data + 8);
        header = 12;
    }
    if (samples > SMUSH_MAX_AUDIO_FRAMES - d->audio_frames) {
        d->damage.bad_audio_chunks++;
        return;
    }
    int16_t *target = d->audio + (size_t)d->audio_frames * channels;
    if (!vima_decode(d, data + header, size - header, samples, channels, target)) {
        // Keep the length so that picture and sound stay together.
        memset(target, 0, (size_t)samples * channels * sizeof *target);
        d->damage.bad_audio_chunks++;
    }
    d->audio_frames += samples;
}

// Picture: Blocky16
// Side of the block a glyph point lies on
typedef enum { EDGE_TOP, EDGE_BOTTOM, EDGE_LEFT, EDGE_RIGHT, EDGE_NONE } glyph_edge;

static glyph_edge glyph_point_edge(int32_t x, int32_t y, int32_t side)
{
    if (y == 0) return EDGE_TOP;
    if (y == side - 1) return EDGE_BOTTOM;
    if (x == 0) return EDGE_LEFT;
    if (x == side - 1) return EDGE_RIGHT;
    return EDGE_NONE;
}

static bool edge_pair(glyph_edge a, glyph_edge b, glyph_edge first, glyph_edge second)
{
    return (a == first && b == second) || (a == second && b == first);
}

// A glyph is the area between the line through two border points and one side of the block.
static uint64_t glyph_make(const uint8_t *xs, const uint8_t *ys, uint32_t a, uint32_t b, int32_t side)
{
    int32_t ax = xs[a], ay = ys[a], bx = xs[b], by = ys[b];
    glyph_edge ea = glyph_point_edge(ax, ay, side), eb = glyph_point_edge(bx, by, side);
    int32_t dx = 0, dy = 0; // direction of the fill from the line
    if (edge_pair(ea, eb, EDGE_TOP, EDGE_BOTTOM)) dx = 1;
    else if (edge_pair(ea, eb, EDGE_LEFT, EDGE_RIGHT) || ea == EDGE_TOP || eb == EDGE_TOP) dy = -1;
    else if (ea == EDGE_BOTTOM || eb == EDGE_BOTTOM) dy = 1;
    else if (ea == EDGE_RIGHT || eb == EDGE_RIGHT) dx = 1;
    else if (ea == EDGE_LEFT || eb == EDGE_LEFT) dx = -1;

    int32_t width = abs(ax - bx), height = abs(ay - by);
    int32_t last = width > height ? width : height;
    uint64_t mask = 0;
    for (int32_t i = 0; i <= last; i++) {
        int32_t x = ax, y = ay;
        if (last != 0) {
            x = (ax * i + bx * (last - i) + last / 2) / last;
            y = (ay * i + by * (last - i) + last / 2) / last;
        }
        do {
            mask |= (uint64_t)1 << (y * side + x);
            x += dx;
            y += dy;
        } while ((dx | dy) != 0 && x >= 0 && y >= 0 && x < side && y < side);
    }
    return mask;
}

// Motion vectors of the codes 0x00 to 0xF4 (x, y)
static const int8_t vector_table[0xf5][2] = SMUSH_VECTORS;

static void blocky_init(smush_decoder *d)
{
    static const uint8_t x4[16] = SMUSH_GLYPH_X4;
    static const uint8_t y4[16] = SMUSH_GLYPH_Y4;
    static const uint8_t x8[16] = SMUSH_GLYPH_X8;
    static const uint8_t y8[16] = SMUSH_GLYPH_Y8;
    for (uint32_t i = 0; i < 256; i++) {
        d->glyph4[i] = (uint16_t)glyph_make(x4, y4, i >> 4, i & 15u, 4);
        uint64_t mask = glyph_make(x8, y8, i >> 4, i & 15u, 8);
        d->glyph8[i][0] = (uint32_t)mask;
        d->glyph8[i][1] = (uint32_t)(mask >> 32);
    }
    for (uint32_t i = 0; i < 0xf5; i++) {
        d->vectors[i] = vector_table[i][0] + vector_table[i][1] * (int32_t)d->info.width;
    }
}

typedef struct {
    smush_decoder *d;
    const uint8_t *data;
    const uint8_t *small_colors; // 4 colors, codes 0xF9 to 0xFC
    const uint8_t *colors;       // 256 colors
    int32_t stride;
    ptrdiff_t last_start[9];     // per block side: last pixel where a reference block may start
} block_reader;

// No length check: an 8x8 block takes BLOCK_MAX_BYTES at most, and that much room is reserved behind every data block.
// decode_blocks checks the end after each 8x8 block.
#define BLOCK_MAX_BYTES (1u + 4u * (1u + 4u * 9u))

static inline const uint8_t *take(block_reader *r, size_t size)
{
    const uint8_t *data = r->data;
    r->data += size;
    return data;
}

static inline uint16_t codebook_color(const block_reader *r, uint32_t index)
{
    return read_le16(r->colors + index * 2u);
}

static inline void fill_block(uint16_t *target, int32_t stride, int32_t side, uint16_t color)
{
    for (int32_t y = 0; y < side; y++, target += stride) {
        for (int32_t x = 0; x < side; x++) target[x] = color;
    }
}

// 11 vectors in the game's films point behind the last row. The original reads the memory behind the picture there; here the
// nearest row of the picture counts.
static void copy_block_at_edge(block_reader *r, uint16_t *target, const uint16_t *reference, ptrdiff_t start,
    int32_t side)
{
    ptrdiff_t count = (ptrdiff_t)r->d->pixel_count;
    r->d->damage.edge_vectors++;
    for (int32_t y = 0; y < side; y++, target += r->stride) {
        for (int32_t x = 0; x < side; x++) {
            ptrdiff_t position = start + (ptrdiff_t)y * r->stride + x;
            while (position >= count) position -= r->stride;
            while (position < 0) position += r->stride;
            target[x] = reference[position];
        }
    }
}

static inline void copy_block(block_reader *r, uint16_t *target, const uint16_t *reference, int32_t offset, int32_t side)
{
    ptrdiff_t start = (target - r->d->db0) + (ptrdiff_t)offset;
    if (start < 0 || start > r->last_start[side]) {
        copy_block_at_edge(r, target, reference, start, side);
        return;
    }
    const uint16_t *source = reference + start;
    for (int32_t y = 0; y < side; y++, target += r->stride, source += r->stride) {
        memcpy(target, source, (size_t)side * sizeof *target);
    }
}

static void glyph_block(block_reader *r, uint16_t *target, int32_t side, bool indexed)
{
    uint32_t index = *take(r, 1);
    uint16_t set, clear;
    if (indexed) {
        const uint8_t *p = take(r, 2);
        set = codebook_color(r, p[0]);
        clear = codebook_color(r, p[1]);
    } else {
        const uint8_t *p = take(r, 4);
        set = read_le16(p);
        clear = read_le16(p + 2);
    }
    if (side == 8) {
        for (uint32_t half = 0; half < 2; half++) {
            uint32_t mask = r->d->glyph8[index][half];
            for (int32_t y = 0; y < 4; y++, target += r->stride) {
                for (int32_t x = 0; x < 8; x++, mask >>= 1) target[x] = mask & 1u ? set : clear;
            }
        }
    } else {
        uint32_t mask = r->d->glyph4[index];
        for (int32_t y = 0; y < 4; y++, target += r->stride) {
            for (int32_t x = 0; x < 4; x++, mask >>= 1) target[x] = mask & 1u ? set : clear;
        }
    }
}

// Codes that mean the same for every block size. False: special case (0xF7, 0xF8, 0xFF).
static inline bool common_code(block_reader *r, uint16_t *target, int32_t side, uint32_t code)
{
    if (code < 0xf5)
{
        copy_block(r, target, r->d->db2, r->d->vectors[code], side);
    } else if (code == 0xf5) {
        copy_block(r, target, r->d->db2, (int16_t)read_le16(take(r, 2)), side);
    } else if (code == 0xf6) {
        copy_block(r, target, r->d->db1, 0, side);
    } else if (code >= 0xf9 && code <= 0xfc) {
        fill_block(target, r->stride, side, read_le16(r->small_colors + (code - 0xf9u) * 2u));
    } else if (code == 0xfd) {
        fill_block(target, r->stride, side, codebook_color(r, *take(r, 1)));
    } else if (code == 0xfe) {
        fill_block(target, r->stride, side, read_le16(take(r, 2)));
    } else {
        return false;
    }
    return true;
}

static void block2(block_reader *r, uint16_t *target)
{
    uint32_t code = *take(r, 1);
    if (common_code(r, target, 2, code)) return;
    uint16_t pixels[4];
    if (code == 0xf7) {
        const uint8_t *p = take(r, 4);
        for (int i = 0; i < 4; i++) pixels[i] = codebook_color(r, p[i]);
    } else { // 0xF8 and 0xFF: four colors
        const uint8_t *p = take(r, 8);
        for (int i = 0; i < 4; i++) pixels[i] = read_le16(p + i * 2);
    }
    target[0] = pixels[0];
    target[1] = pixels[1];
    target[r->stride] = pixels[2];
    target[r->stride + 1] = pixels[3];
}

static void block4(block_reader *r, uint16_t *target)
{
    uint32_t code = *take(r, 1);
    if (common_code(r, target, 4, code)) return;
    if (code != 0xff) {
        glyph_block(r, target, 4, code == 0xf7);
        return;
    }
    block2(r, target);
    block2(r, target + 2);
    block2(r, target + 2 * r->stride);
    block2(r, target + 2 * r->stride + 2);
}

static void block8(block_reader *r, uint16_t *target)
{
    uint32_t code = *take(r, 1);
    if (common_code(r, target, 8, code)) return;
    if (code != 0xff) {
        glyph_block(r, target, 8, code == 0xf7);
        return;
    }
    block4(r, target);
    block4(r, target + 4);
    block4(r, target + 4 * r->stride);
    block4(r, target + 4 * r->stride + 4);
}

static bool decode_blocks(smush_decoder *d, const uint8_t *header, const uint8_t *data, const uint8_t *end)
{
    int32_t stride = (int32_t)d->info.width;
    block_reader reader = {.d = d, .data = data, .small_colors = header + 0x18, .colors = header + 0x28, .stride = stride};
    for (int32_t side = 2; side <= 8; side *= 2) {
        reader.last_start[side] = (ptrdiff_t)d->pixel_count - (ptrdiff_t)(side - 1) * stride - side;
    }
    for (uint32_t y = 0; y < d->info.height; y += 8) {
        uint16_t *row = d->db0 + (size_t)y * d->info.width;
        for (uint32_t x = 0; x < d->info.width; x += 8) {
            block8(&reader, row + x);
            if (reader.data > end) return false;
        }
    }
    return true;
}

// Run lengths over bytes. With `colors` the bytes are color numbers, otherwise raw picture data.
static bool decode_runs(uint16_t *target, size_t pixel_count, const uint8_t *data, const uint8_t *end,
    const uint8_t *colors)
{
    size_t total = colors != NULL ? pixel_count : pixel_count * 2u;
    size_t position = 0;
    uint8_t *bytes = (uint8_t *)target;
    while (position < total) {
        if (data >= end) return false;
        uint32_t code = *data++;
        size_t run = (code >> 1) + 1u;
        if (run > total - position) run = total - position;
        bool repeat = (code & 1u) != 0;
        if ((size_t)(end - data) < (repeat ? 1u : run)) return false;
        if (colors == NULL) {
            if (repeat) memset(bytes + position, *data, run);
            else memcpy(bytes + position, data, run);
        } else {
            for (size_t i = 0; i < run; i++) target[position + i] = read_le16(colors + data[repeat ? 0 : i] * 2u);
        }
        position += run;
        data += repeat ? 1u : run;
    }
    return true;
}

static void fill_pixels(uint16_t *target, size_t count, uint16_t color)
{
    for (size_t i = 0; i < count; i++) target[i] = color;
}

static void video_chunk(smush_decoder *d, const uint8_t *data, size_t size, bool *changed)
{
    if (size < BL16_HEADER_BYTES || read_le32(data + 8) != d->info.width || read_le32(data + 12) != d->info.height)
{
        d->damage.bad_video_chunks++;
        return;
    }
    int32_t sequence = (int16_t)read_le16(data + 0x10);
    uint32_t method = data[0x12], rotation = data[0x13];
    const uint8_t *colors = data + 0x28;
    const uint8_t *stream = data + BL16_HEADER_BYTES, *end = data + size;
    size_t stream_size = size - BL16_HEADER_BYTES;
    if (sequence == 0) {
        uint16_t background = read_le16(data + 0x20);
        fill_pixels(d->db1, d->pixel_count, background);
        fill_pixels(d->db2, d->pixel_count, background);
        d->last_sequence = -1;
    }
    bool follows = sequence == d->last_sequence + 1;
    bool complete = true, drawn = true;
    size_t bytes = d->pixel_count * 2u;
    switch (method) {
    case 0: // raw RGB565
        complete = stream_size >= bytes;
        if (complete) memcpy(d->db0, stream, bytes);
        break;
    case 2:
        drawn = follows;
        if (follows) complete = decode_blocks(d, data, stream, end);
        else d->damage.lost_sync++;
        break;
    case 3:
        memcpy(d->db0, d->db2, bytes);
        break;
    case 4:
        memcpy(d->db0, d->db1, bytes);
        break;
    case 5:
        complete = decode_runs(d->db0, d->pixel_count, stream, end, NULL);
        break;
    case 6:
        complete = stream_size >= d->pixel_count;
        if (complete) {
            for (size_t i = 0; i < d->pixel_count; i++) d->db0[i] = read_le16(colors + stream[i] * 2u);
        }
        break;
    case 8:
        complete = decode_runs(d->db0, d->pixel_count, stream, end, colors);
        break;
    default: // 1 and 7 (half size) do not occur in the game's films
        drawn = false;
        d->damage.bad_video_chunks++;
        break;
    }
    if (!complete) d->damage.bad_video_chunks++;
    if (drawn) {
        d->shown = d->db0;
        *changed = true;
    }
    if (follows && rotation == 1) {
        uint16_t *swap = d->db0;
        d->db0 = d->db2;
        d->db2 = swap;
    } else if (follows && rotation == 2) {
        uint16_t *oldest = d->db1;
        d->db1 = d->db2;
        d->db2 = d->db0;
        d->db0 = oldest;
    }
    d->last_sequence = sequence;
}

// Container
static smush_status stream_status(const byte_stream *s)
{
    return s->read_failed ? SMUSH_ERROR_READ : s->corrupt && !s->input_ended ? SMUSH_ERROR_GZIP : SMUSH_ERROR_READ;
}

static bool stream_skip(byte_stream *s, uint32_t size)
{
    uint8_t scratch[256];
    while (size != 0) {
        uint32_t part = size < sizeof scratch ? size : (uint32_t)sizeof scratch;
        if (stream_read(s, scratch, part) != part) return false;
        size -= part;
    }
    return true;
}

// Header block "FLHD": picture size (again) and sound format
static bool parse_stream_header(smush_decoder *d, uint32_t size)
{
    while (size >= 8)
{
        uint8_t chunk[8], body[12];
        if (stream_read(&d->stream, chunk, 8) != 8) return false;
        size -= 8;
        uint32_t tag = read_be32(chunk), body_size = read_be32(chunk + 4);
        if (body_size > size) return false;
        uint32_t used = 0;
        if (tag == TAG('W', 'a', 'v', 'e') && body_size >= 8 && d->info.audio_rate == 0) {
            used = body_size < sizeof body ? 8u : 12u;
            if (stream_read(&d->stream, body, used) != used) return false;
            uint32_t rate = read_le32(body), channels = read_le32(body + 4);
            if (rate < 4000 || rate > 48000 || channels < 1 || channels > 2) return false;
            d->info.audio_rate = rate;
            d->info.audio_channels = channels;
            if (used == 12) d->info.audio_frames = read_le32(body + 8) / (2u * channels);
        }
        if (!stream_skip(&d->stream, body_size - used)) return false;
        size -= body_size;
        if ((body_size & 1u) != 0 && size != 0) {
            if (!stream_skip(&d->stream, 1)) return false;
            size--;
        }
    }
    return stream_skip(&d->stream, size);
}

static smush_status open_movie(smush_decoder *d, smush_read_fn read, void *user)
{
    uint8_t header[16 + 0x18];
    if (!stream_open(&d->stream, read, user)) return d->stream.read_failed ? SMUSH_ERROR_READ : SMUSH_ERROR_FORMAT;
    if (stream_read(&d->stream, header, sizeof header) != sizeof header) return stream_status(&d->stream);
    if (read_be32(header) != TAG('S', 'A', 'N', 'M') || read_be32(header + 8) != TAG('S', 'H', 'D', 'R')) {
        return SMUSH_ERROR_FORMAT;
    }
    uint32_t header_size = read_be32(header + 12);
    const uint8_t *h = header + 16;
    d->info.frame_count = read_le16(h + 2);
    d->info.width = read_le16(h + 8);
    d->info.height = read_le16(h + 10);
    d->info.frame_time_us = read_le32(h + 14);
    uint32_t largest = read_le32(h + 18);
    if (header_size < 0x18 || header_size > 65536 || d->info.width == 0 || d->info.height == 0
        || d->info.width > SMUSH_MAX_WIDTH || d->info.height > SMUSH_MAX_HEIGHT
        || d->info.width % 8 != 0 || d->info.height % 8 != 0
        || largest < 16 || largest > SMUSH_MAX_FRAME_BYTES) {
        return SMUSH_ERROR_FORMAT;
    }
    if (d->info.frame_time_us < 10000 || d->info.frame_time_us > 1000000) d->info.frame_time_us = 66667;
    if (!stream_skip(&d->stream, header_size - 0x18 + (header_size & 1u))) return stream_status(&d->stream);

    uint8_t chunk[8];
    if (stream_read(&d->stream, chunk, 8) != 8) return stream_status(&d->stream);
    if (read_be32(chunk) != TAG('F', 'L', 'H', 'D') || read_be32(chunk + 4) > 65536) return SMUSH_ERROR_FORMAT;
    if (!parse_stream_header(d, read_be32(chunk + 4))) return SMUSH_ERROR_FORMAT;

    // One allocation for three pictures, one data block and the sound of one picture
    d->pixel_count = (size_t)d->info.width * d->info.height;
    d->frame_capacity = largest;
    size_t frame_bytes = (largest + BLOCK_MAX_BYTES + 3u) & ~(size_t)3u;
    size_t picture = d->pixel_count * sizeof(uint16_t);
    size_t sound = (size_t)SMUSH_MAX_AUDIO_FRAMES * d->info.audio_channels * sizeof(int16_t);
    size_t total = picture * 3u + frame_bytes + sound;
    uint8_t *block = malloc(total);
    if (block == NULL) return SMUSH_ERROR_MEMORY;
    memset(block, 0, picture * 3u + frame_bytes);
    d->pictures = (uint16_t *)(void *)block;
    d->db0 = d->pictures;
    d->db1 = (uint16_t *)(void *)(block + picture);
    d->db2 = (uint16_t *)(void *)(block + picture * 2u);
    d->shown = d->db2;
    d->frame = block + picture * 3u;
    d->audio = (int16_t *)(void *)(d->frame + frame_bytes);
    d->info.memory_bytes = sizeof *d + total;
    d->last_sequence = -1;
    blocky_init(d);
    vima_init(d);
    return SMUSH_OK;
}

smush_decoder *smush_open(smush_read_fn read, void *user, smush_info *info, smush_status *status)
{
    smush_status result = SMUSH_ERROR_ARGUMENT;
    smush_decoder *d = NULL;
    if (read != NULL) {
        d = malloc(sizeof *d);
        result = SMUSH_ERROR_MEMORY;
    }
    if (d != NULL) {
        memset(d, 0, offsetof(smush_decoder, stream));
        result = open_movie(d, read, user);
        if (result == SMUSH_OK && info != NULL) *info = d->info;
    }
    if (status != NULL) *status = result;
    if (result != SMUSH_OK && d != NULL) {
        smush_close(d);
        d = NULL;
    }
    return d;
}

smush_status smush_next_frame(smush_decoder *d, smush_frame *frame)
{
    if (d == NULL || frame == NULL) return SMUSH_ERROR_ARGUMENT;
    if (d->final_status != SMUSH_OK) return d->final_status;
    uint32_t size;
    for (;;) {
        uint8_t chunk[8];
        size_t count = d->frame_index < d->info.frame_count ? stream_read(&d->stream, chunk, 8) : 0;
        if (count != 8) {
            d->final_status = count == 0 && !d->stream.corrupt && !d->stream.read_failed ? SMUSH_END
                                                                                      : stream_status(&d->stream);
            return d->final_status;
        }
        size = read_be32(chunk + 4);
        if (read_be32(chunk) == TAG('F', 'R', 'M', 'E')) break;
        // Skip other blocks such as ANNO
        if (size > SMUSH_MAX_FRAME_BYTES) {
            d->final_status = SMUSH_ERROR_FORMAT;
            return d->final_status;
        }
        if (!stream_skip(&d->stream, size + (size & 1u))) {
            d->final_status = stream_status(&d->stream);
            return d->final_status;
        }
    }
    if (size > d->frame_capacity) {
        d->final_status = SMUSH_ERROR_FORMAT;
        return d->final_status;
    }
    if (stream_read(&d->stream, d->frame, size) != size || ((size & 1u) != 0 && !stream_skip(&d->stream, 1))) {
        d->final_status = stream_status(&d->stream);
        return d->final_status;
    }

    bool changed = false;
    d->audio_frames = 0;
    const uint8_t *data = d->frame;
    uint32_t left = size;
    while (left >= 8) {
        uint32_t tag = read_be32(data), part = read_be32(data + 4);
        data += 8;
        left -= 8;
        if (part > left) {
            d->damage.bad_video_chunks++;
            break;
        }
        if (tag == TAG('B', 'l', '1', '6')) video_chunk(d, data, part, &changed);
        else if (tag == TAG('W', 'a', 'v', 'e')) audio_chunk(d, data, part);
        uint32_t step = part + (part & 1u);
        if (step > left) step = left;
        data += step;
        left -= step;
    }

    frame->pixels = d->shown;
    frame->width = d->info.width;
    frame->height = d->info.height;
    frame->index = d->frame_index;
    frame->time_us = (uint64_t)d->frame_index * d->info.frame_time_us;
    frame->changed = changed;
    frame->audio = d->audio_frames != 0 ? d->audio : NULL;
    frame->audio_frames = d->audio_frames;
    d->frame_index++;
    return SMUSH_OK;
}

smush_damage smush_get_damage(const smush_decoder *d)
{
    smush_damage none = {0, 0, 0, 0};
    return d != NULL ? d->damage : none;
}

void smush_close(smush_decoder *d)
{
    if (d == NULL) return;
    free(d->pictures);
    free(d);
}

