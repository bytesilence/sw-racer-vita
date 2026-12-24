#include "hud_sprite_cache.h"

#include "face_pack_live.h"
#include "race_tick.h"

#include <inttypes.h>
#include <string.h>

enum {
    SPRITES = 128, PAGES = 8, FACES = 8, POINTS = 4 * FACES, STATE_RANGES = 4,
    CAMERA = 0x00df7f2c, CURSORS = 0x00deb0f0, FACE_COUNT = 0x006930c8, ALPHA_COUNT = 0x00af30d8,
    FACE_CACHE = 0x005330c0, CACHE_LIMIT = 1024, CURSOR_LIMIT = 0x14000,
};

enum { XYZ, UV, RGBA, STREAMS };

static const struct {
    uint32_t address;
    unsigned components;
} streams[STREAMS] = {{0x009630d0, 3}, {0x00a530d8, 2}, {0x005430c8, 4}};

static const struct {
    uint32_t address;
    unsigned words;
} side_state[STATE_RANGES] = {{0x0050c0cc, 1}, {0x0050c734, 6}, {0x00e996a4, 1}, {0x00e37530, 4}};

typedef struct {
    uint32_t load, arguments[4], sprite[8], texture[5], pages[PAGES][2];
    uint32_t camera, frustum, near, width, height, clipping[4];
    uint32_t sprite_modes[4], material_mode, active_material;
    uint16_t control, reserved;
} SpriteKey;

typedef struct {
    uint32_t words[16];
    PackedVertex vertices[4];
    uint16_t compare;
    bool packed;
} CachedFace;

typedef struct {
    unsigned count, points[STREAMS];
    uint16_t status;
    CachedFace face[FACES];
    float xyz[POINTS][3], uv[POINTS][2], rgba[POINTS][4];
    uint32_t state[STATE_RANGES][6];
} SpritePacket;

static struct {
    SpriteKey key;
    SpritePacket packet;
    unsigned owner;
    bool present, verified, unsupported;
} cache[SPRITES];

static struct {
    unsigned slot, counts[2];
    uint32_t cursor[STREAMS], stack, unknown;
    bool active;
} capture;
static uint32_t current_load = UINT32_MAX;
static unsigned reused, original, witnessed, matching, faces_reused;
static unsigned changed, capturing, untracked, invalid;
static bool reported_unknown;
static FILE *logfile;

static bool read_data(uint32_t address, void *target, size_t bytes)
{
    const void *source = race_tick_mapped_read(address, bytes);
    if (!source) return false;
    memcpy(target, source, bytes);
    return true;
}

static bool read_key(SpriteKey *key, uint32_t load, uint32_t stack, uint16_t control)
{
    enum { TEXTURE_PAGES = 3, TEXTURE_TABLE = 4 };
    *key = (SpriteKey){.load = load, .control = control};
    if (!read_data(stack + 4, key->arguments, sizeof(key->arguments))
        || !read_data(key->arguments[0], key->sprite, sizeof(key->sprite))
        || (key->sprite[5] & 0x20) == 0 || (key->sprite[5] & key->arguments[1]) == 0
        || !key->sprite[7] || !read_data(key->sprite[7], key->texture, sizeof(key->texture))) return false;
    const unsigned pages = key->texture[TEXTURE_PAGES] & 0xffff;
    if (!pages || pages > PAGES || !key->texture[TEXTURE_TABLE]
        || !read_data(key->texture[TEXTURE_TABLE], key->pages, pages * sizeof(*key->pages))) return false;
    return read_data(CAMERA, &key->camera, sizeof(key->camera)) && key->camera
        && read_data(key->camera + 0x48, &key->frustum, sizeof(key->frustum)) && key->frustum
        && read_data(key->frustum + 4, &key->near, sizeof(key->near))
        && read_data(0x00ec86c4, &key->width, sizeof(key->width))
        && read_data(0x00ec85e8, &key->height, sizeof(key->height))
        && read_data(0x0050c734, key->clipping, sizeof(key->clipping))
        && read_data(0x0050c9fc, key->sprite_modes, sizeof(key->sprite_modes))
        && read_data(0x0050c744, &key->material_mode, sizeof(key->material_mode))
        && read_data(0x00e996a4, &key->active_material, sizeof(key->active_material));
}

static bool read_position(unsigned counts[2], uint32_t cursor[STREAMS])
{
    return read_data(FACE_COUNT, counts, sizeof(*counts)) && counts[0] < CACHE_LIMIT
        && read_data(ALPHA_COUNT, counts + 1, sizeof(*counts)) && counts[1] < CACHE_LIMIT
        && read_data(CURSORS, cursor, STREAMS * sizeof(*cursor))
        && cursor[XYZ] <= CURSOR_LIMIT - 80 && cursor[UV] <= CURSOR_LIMIT - 80 && cursor[RGBA] <= CURSOR_LIMIT - 80;
}

static bool within(uint32_t address, size_t bytes, uint32_t start, size_t capacity)
{
    return address >= start && bytes <= capacity && address - start <= capacity - bytes;
}

void hud_sprite_cache_write(uint32_t address, size_t bytes)
{
    if (!capture.active || capture.unknown) return;
    if (within(address, bytes, capture.stack - 0x1400, 0x1414)
        || within(address, bytes, CURSORS, STREAMS * sizeof(uint32_t))
        || within(address, bytes, FACE_COUNT, sizeof(uint32_t))
        || within(address, bytes, FACE_CACHE + capture.counts[0] * 64, FACES * 64)) return;
    for (unsigned i = 0; i < STREAMS; ++i) {
        const unsigned stride = streams[i].components * sizeof(float);
        if (within(address, bytes, streams[i].address + capture.cursor[i] * stride, POINTS * stride)) return;
    }
    for (unsigned i = 0; i < STATE_RANGES; ++i) {
        if (within(address, bytes, side_state[i].address, side_state[i].words * sizeof(uint32_t))) return;
    }
    capture.unknown = address;
}

static bool build_packet(SpritePacket *packet, uint16_t status, uint32_t near_bits)
{
    unsigned counts[2];
    uint32_t cursor[STREAMS];
    memset(packet, 0, sizeof(*packet));
    if (!read_position(counts, cursor) || counts[1] != capture.counts[1] || counts[0] <= capture.counts[0]
        || counts[0] - capture.counts[0] > FACES) return false;
    packet->count = counts[0] - capture.counts[0];
    packet->status = status;
    float *payload[] = {&packet->xyz[0][0], &packet->uv[0][0], &packet->rgba[0][0]};
    float near;
    memcpy(&near, &near_bits, sizeof(near));
    for (unsigned i = 0; i < STREAMS; ++i) {
        if (cursor[i] < capture.cursor[i] || cursor[i] - capture.cursor[i] > POINTS) return false;
        const unsigned stride = streams[i].components * sizeof(float);
        packet->points[i] = cursor[i] - capture.cursor[i];
        if (!read_data(streams[i].address + capture.cursor[i] * stride, payload[i], packet->points[i] * stride))
            return false;
    }
    for (unsigned i = 0; i < packet->count; ++i) {
        CachedFace *face = &packet->face[i];
        uint32_t *words = face->words;
        if (!read_data(FACE_CACHE + (capture.counts[0] + i) * 64, words, sizeof(face->words))
            || words[2] != 4 || words[1] != 1 || !words[7]) return false;
        for (unsigned j = 0; j < STREAMS; ++j) {
            const unsigned stride = streams[j].components * sizeof(float);
            const uint32_t base = streams[j].address + capture.cursor[j] * stride;
            if (!within(words[4 + j], 4 * stride, base, packet->points[j] * stride)
                || (words[4 + j] - base) % stride) return false;
            words[4 + j] -= base;
        }
        words[3] = 0; // The original leaves this unused word untouched.
        const FacePack job = {.xyz = (const void *)((const uint8_t *)payload[XYZ] + words[4]),
            .uv = (const void *)((const uint8_t *)payload[UV] + words[5]),
            .rgba = (const void *)((const uint8_t *)payload[RGBA] + words[6]), .count = 4,
            .flags = words[0], .lighting = 1, .near_plane = near};
        FacePack geometry = job;
        memcpy(geometry.uv_bias, words + 14, sizeof(geometry.uv_bias));
        const PackedVertex empty[4] = {0};
        face->packed = pack_face_screen_quad(&geometry, empty, face->vertices, &face->compare);
    }
    for (unsigned i = 0; i < STATE_RANGES; ++i) {
        if (!read_data(side_state[i].address, packet->state[i], side_state[i].words * sizeof(uint32_t))) return false;
    }
    return true;
}

static bool publish_packet(const SpritePacket *packet, uint32_t near)
{
    unsigned counts[2];
    uint32_t cursor[STREAMS], base[STREAMS];
    if (!read_position(counts, cursor) || packet->count > CACHE_LIMIT - counts[0]) return false;
    uint32_t *faces = race_tick_mapped_write(FACE_CACHE + counts[0] * 64, packet->count * 64);
    uint32_t *count_out = race_tick_mapped_write(FACE_COUNT, sizeof(*count_out));
    uint32_t *cursor_out = race_tick_mapped_write(CURSORS, sizeof(cursor));
    if (!faces || !count_out || !cursor_out) return false;
    void *output[STREAMS], *state[STATE_RANGES];
    unsigned bytes[STREAMS];
    const void *payload[] = {packet->xyz, packet->uv, packet->rgba};
    for (unsigned i = 0; i < STREAMS; ++i) {
        const unsigned stride = streams[i].components * sizeof(float);
        base[i] = streams[i].address + cursor[i] * stride;
        bytes[i] = packet->points[i] * stride;
        output[i] = race_tick_mapped_write(base[i], bytes[i]);
        if (!output[i]) return false;
    }
    for (unsigned i = 0; i < STATE_RANGES; ++i) {
        state[i] = race_tick_mapped_write(side_state[i].address, side_state[i].words * sizeof(uint32_t));
        if (!state[i]) return false;
    }
    for (unsigned i = 0; i < STREAMS; ++i) {
        memcpy(output[i], payload[i], bytes[i]);
        cursor_out[i] = cursor[i] + packet->points[i];
    }
    for (unsigned i = 0; i < STATE_RANGES; ++i)
        memcpy(state[i], packet->state[i], side_state[i].words * sizeof(uint32_t));

    for (unsigned i = 0; i < packet->count; ++i) {
        const CachedFace *face = &packet->face[i];
        uint32_t *destination = faces + i * 16;
        const uint32_t unused = destination[3];
        memcpy(destination, face->words, sizeof(face->words));
        destination[3] = unused;
        for (unsigned j = 0; j < STREAMS; ++j) destination[4 + j] += base[j];
        if (face->packed)
            face_pack_hud_packet_note(destination[4], destination[7], near, destination[0], destination + 14,
                face->compare, face->vertices);
    }
    *count_out = counts[0] + packet->count;
    return true;
}

void hud_sprite_cache_frame(FILE *report)
{
    reused = original = witnessed = matching = faces_reused = changed = capturing = untracked = invalid = 0;
    capture.active = false;
    logfile = report;
}

HudSpriteResult hud_sprite_cache_begin(unsigned id, uint32_t load, uint32_t stack, uint16_t control, uint16_t *status)
{
    if (current_load != load) {
        memset(cache, 0, sizeof(cache));
        current_load = load;
    }
    SpriteKey key;
    if (!read_key(&key, load, stack, control)) return HUD_SPRITE_ORIGINAL;
    if (stack < 0x1400 || (*status & 0x3800) || (control & 0x0c00)) return HUD_SPRITE_ORIGINAL;
    const unsigned owner = 1 + id * 2 + (key.arguments[1] == 0x800);
    unsigned slot = (owner * 53) % SPRITES;
    for (unsigned tries = 0; cache[slot].owner && cache[slot].owner != owner; ++tries) {
        if (tries == SPRITES - 1) return HUD_SPRITE_ORIGINAL;
        slot = (slot + 1) % SPRITES;
    }
    if (!cache[slot].owner || memcmp(&key, &cache[slot].key, sizeof(key))) {
        cache[slot].owner = owner;
        cache[slot].key = key;
        ++changed;
        cache[slot].present = cache[slot].verified = cache[slot].unsupported = false;
        ++original;
        return HUD_SPRITE_ORIGINAL;
    }
    if (cache[slot].verified && publish_packet(&cache[slot].packet, key.near)) {
        *status = cache[slot].packet.status;
        faces_reused += cache[slot].packet.count;
        ++reused;
        return HUD_SPRITE_REUSED;
    }
    ++original;
    if (cache[slot].unsupported || cache[slot].verified || !read_position(capture.counts, capture.cursor))
        return HUD_SPRITE_ORIGINAL;
    capture.slot = slot;
    capture.stack = stack;
    capture.unknown = 0;
    capture.active = true;
    ++capturing;
    return HUD_SPRITE_RECORD;
}

void hud_sprite_cache_end(bool completed, uint16_t status)
{
    if (!capture.active) return;
    capture.active = false;
    const unsigned slot = capture.slot;
    if (capture.unknown && !reported_unknown) {
        fprintf(logfile, "race_hud_sprite_packet_unknown=%08" PRIx32 "\n", capture.unknown);
        reported_unknown = true;
    }
    SpritePacket packet;
    if (!completed) ++untracked;
    if (!completed || capture.unknown || !build_packet(&packet, status, cache[slot].key.near)) {
        ++invalid;
        cache[slot].unsupported = true;
        return;
    }
    ++witnessed;
    if (cache[slot].present) {
        cache[slot].verified = !memcmp(&packet, &cache[slot].packet, sizeof(packet));
        cache[slot].unsupported = !cache[slot].verified;
        matching += cache[slot].verified;
    } else {
        cache[slot].packet = packet;
        cache[slot].present = true;
    }
}

void hud_sprite_cache_report(FILE *report, unsigned frame)
{
    fprintf(report, "race_hud_sprite_packets frame=%u reused=%u faces=%u original=%u recorded=%u verified=%u"
        " changed=%u capturing=%u untracked=%u invalid=%u\n",
        frame, reused, faces_reused, original, witnessed, matching, changed, capturing, untracked, invalid);
}
