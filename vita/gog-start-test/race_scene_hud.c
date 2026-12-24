#include "race_scene_hud.h"

#include <math.h>
#include <string.h>

enum {
    SCENE_HUD_MODE = 0x0050c040, SCENE_HUD_FLAGS = 0x0050c048, SCENE_HUD_DRAW_MASK = 0x00e98e90,
    SCENE_HUD_PAUSED = 0x0050c5f0, SCENE_HUD_TIMED_MESSAGE = 0x004c3e40,
    SCENE_HUD_SCROLL = 0x004c1cb4, SCENE_HUD_TEMP_SPRITES = 0x0050b6fc,
    SCENE_HUD_SPRITE_COUNT = 0x004b91b8, SCENE_HUD_SPRITES = 0x00e9ba60,
    SCENE_HUD_TEXT_ONE = 0x0050c750, SCENE_HUD_TEXT_TWO = 0x0050c758,
    SCENE_HUD_DOTS = 0x0050c764, SCENE_HUD_RNG = 0x0050cb7c, SCENE_HUD_RNG_READY = 0x0050cb80,
    SCENE_HUD_PROJECTED = 0x0050c084, SCENE_HUD_DIRTY_RECT_COUNT = 0x0050cd10,
    SCENE_HUD_DIRTY_RECTS = 0x00e22720, SCENE_HUD_DIRTY_RECT_LIMIT = 31,
    SCENE_HUD_FRAME_DELTA = 0x00e22a40, SCENE_HUD_SCROLL_ZERO = 0x004aca9c,
    SCENE_HUD_SPRITE_VIEWPORT = 0x0050c734, SCENE_HUD_SPRITE_TINT = 0x004bfa0c,
    SCENE_HUD_SPRITE_DISABLED = 0x0050c058,
    SCENE_HUD_SPRITE_MODE = 0x004c3db8, SCENE_HUD_DRAW_STATE = 0x00e996a0,
    HUD_MAP_POINTS = 0x00e2c080, HUD_MAP_CLASSES = 0x00e345a0, HUD_MAP_OPACITY = 0x004c5298,
    HUD_FONT_LIST = 0x00e99720, HUD_FONT_COUNT = 0x0050c0c0, HUD_FONT_CURRENT = 0x0050c0c4,
    HUD_FONT_MODE = 0x0050c0c8, HUD_FONT_MATERIAL_ACTIVE = 0x0050c0cc,
    HUD_GLYPH_BOUNDS = 0x0050c09c, HUD_GLYPH_HALF = 0x0050c0ac, HUD_GLYPH_CLIPPING = 0x0050c0b0,
    HUD_GLYPH_CLIP = 0x00e99750, HUD_GLYPH_METRICS = 0x00e996fc, HUD_GLYPH_X = 0x00e99740,
    HUD_GLYPH_SPACING = 0x00e99760, HUD_GLYPH_COLOR_SET = 0x00e99764,
    HUD_GLYPH_COLOR = 0x00e37530, HUD_GLYPH_MATERIAL = 0x00e996a4,
    HUD_CAMERA = 0x00df7f2c, HUD_DISPLAY_WIDTH = 0x00ec86c4, HUD_DISPLAY_HEIGHT = 0x00ec85e8,
    HUD_TEXT_STRINGS_ONE = 0x00e2c380, HUD_TEXT_STRINGS_TWO = 0x00e303a0, HUD_TEXT_STRING_BYTES = 128,
    HUD_TEXT_PALETTE = 0x004bf9e8, HUD_TEXT_LINE_LIMIT = 0x0050c0b4, HUD_TEXT_CURSOR = 0x0050c0b8,
    HUD_TEXT_ADVANCE = 0x0050c0bc, HUD_TEXT_ALTERNATE_LINES = 0x00e99768,
};

static bool read_word(RaceSceneResolve *resolve, uint32_t guest, uint32_t *word)
{
    const void *live = resolve(guest, sizeof(*word));
    if (!live) return false;
    memcpy(word, live, sizeof(*word));
    return true;
}

static bool read_float(RaceSceneResolve *resolve, uint32_t guest, float *value)
{
    const void *live = resolve(guest, sizeof(*value));
    if (!live) return false;
    memcpy(value, live, sizeof(*value));
    return true;
}

static int16_t signed_half(const void *source)
{
    int16_t value;
    memcpy(&value, source, sizeof(value));
    return value;
}

static bool resident_hud_material(RaceSceneResolve *resolve, uint32_t material)
{
    uint32_t mode, texture, handle;
    return material && material <= UINT32_MAX - 0x90 && read_word(resolve, material + 0x7c, &mode)
        && read_word(resolve, material + 0x90, &texture) && texture && texture <= UINT32_MAX - 0x80
        && read_word(resolve, texture + 0x80, &handle) && handle;
}

static bool capture_hud_near(RaceSceneResolve *resolve, float *near_plane)
{
    uint32_t width, height, camera, clip;
    return read_word(resolve, HUD_DISPLAY_WIDTH, &width) && width == 640
        && read_word(resolve, HUD_DISPLAY_HEIGHT, &height) && height == 480
        && read_word(resolve, HUD_CAMERA, &camera) && camera && camera <= UINT32_MAX - 0x48
        && read_word(resolve, camera + 0x48, &clip) && clip && clip <= UINT32_MAX - 4
        && read_float(resolve, clip + 4, near_plane) && *near_plane >= 0x1p-16f && *near_plane <= 1048576.0f;
}

static RaceSceneHudMapGlyph capture_map_glyph(RaceSceneResolve *resolve, uint32_t font,
    const uint8_t *font_state, uint32_t glyphs, unsigned letter)
{
    enum { FONT_FIRST = 0x5a, FONT_LAST = 0x5b, GLYPH_SIZE = 16 };
    RaceSceneHudMapGlyph result = {0};
    if (letter < font_state[FONT_FIRST] || letter > font_state[FONT_LAST]) return result;
    const unsigned offset = (letter - font_state[FONT_FIRST]) * GLYPH_SIZE;
    if (glyphs > UINT32_MAX - offset) return result;
    const uint8_t *metric = resolve(glyphs + offset, GLYPH_SIZE);
    uint32_t page_count;
    if (!metric || (int8_t)metric[0] < 0 || !read_word(resolve, font + 4, &page_count)
        || page_count > SCENE_HUD_FONT_PAGES || metric[0] >= page_count
        || !read_word(resolve, font + 8 + metric[0] * 4, &result.material)
        || !resident_hud_material(resolve, result.material)) return (RaceSceneHudMapGlyph){0};
    result.x_offset = signed_half(metric + 6);
    result.y_offset = signed_half(metric + 4);
    result.width = signed_half(metric + 12);
    result.height = signed_half(metric + 14);
    result.u = signed_half(metric + 8);
    result.v = signed_half(metric + 10);
    result.spacing = (font_state[0] || font_state[1] || font_state[2] || font_state[3]) ? 0 : (int8_t)metric[1];
    if (result.width <= 0 || result.height <= 0 || result.width > 64 || result.height > 128
        || result.u < 0 || result.u > 64 - result.width || result.v < 0 || result.v > 128 - result.height)
        return (RaceSceneHudMapGlyph){0};
    return result;
}

static void capture_map_source(RaceSceneHudMapSource *map, RaceSceneResolve *resolve, unsigned dots)
{
    *map = (RaceSceneHudMapSource){.dots = dots};
    if (!dots) {
        map->available = true;
        return;
    }
    uint32_t count, glyphs;
    if (!capture_hud_near(resolve, &map->near_plane)
        || !read_word(resolve, HUD_FONT_COUNT, &count) || !count || count > SCENE_HUD_FONTS
        || !read_word(resolve, HUD_FONT_LIST, &map->font) || !map->font || map->font > UINT32_MAX - 0x60
        || !read_word(resolve, map->font + 0x5c, &glyphs) || !glyphs
        || !read_float(resolve, HUD_MAP_OPACITY, &map->opacity) || !(map->opacity >= 0.0f)
        || !(map->opacity <= 1.0f)) return;
    const uint8_t *font = resolve(map->font, 0x60);
    if (!font) return;
    map->dot = capture_map_glyph(resolve, map->font, font, glyphs, '.');
    map->cross = capture_map_glyph(resolve, map->font, font, glyphs, 'X');
    map->available = map->dot.material != 0;
}

static bool capture_hud_font(RaceSceneHudFont *source, RaceSceneResolve *resolve, uint32_t guest)
{
    _Static_assert(sizeof(RaceSceneHudFontGlyph) == 16, "guest font glyph layout");
    uint32_t glyphs, pages;
    const uint8_t *font = guest <= UINT32_MAX - 0x60 && guest ? resolve(guest, 0x60) : NULL;
    if (!font || !read_word(resolve, guest + 4, &pages) || !pages || pages > SCENE_HUD_FONT_PAGES
        || !read_word(resolve, guest + 0x5c, &glyphs) || !glyphs) return false;
    const unsigned first = font[0x5a] > SCENE_HUD_ASCII_FIRST ? font[0x5a] : SCENE_HUD_ASCII_FIRST;
    const unsigned last = font[0x5b] < SCENE_HUD_ASCII_LAST ? font[0x5b] : SCENE_HUD_ASCII_LAST;
    const unsigned offset = (first - font[0x5a]) * sizeof(RaceSceneHudFontGlyph);
    if (first > last || glyphs > UINT32_MAX - offset) return false;
    const unsigned bytes = (last - first + 1) * sizeof(RaceSceneHudFontGlyph);
    const void *metrics = resolve(glyphs + offset, bytes);
    if (!metrics) return false;

    source->guest = guest;
    source->first = first;
    source->last = last;
    source->uppercase_only = font[0x5b] < 'a';
    source->line_height = signed_half(font + 0x4c);
    memcpy(source->glyphs, metrics, bytes);
    memset(source->materials, 0, sizeof(source->materials));
    for (unsigned page = 0; page < pages; ++page) {
        uint32_t material;
        if (read_word(resolve, guest + 8 + page * 4, &material) && resident_hud_material(resolve, material))
            source->materials[page] = material;
    }
    return true;
}

static void capture_text_source(RaceSceneHudTextSource *source, RaceSceneResolve *resolve, unsigned text1, unsigned text2)
{
    source->font_count = 0;
    source->entries[0] = text1;
    source->entries[1] = text2;
    uint32_t count;
    if (!(text1 || text2) || !capture_hud_near(resolve, &source->near_plane)
        || !read_word(resolve, HUD_FONT_COUNT, &count) || !count || count > SCENE_HUD_FONTS) return;
    const uint8_t *palette = resolve(HUD_TEXT_PALETTE, sizeof(source->palette));
    if (!palette) return;
    memcpy(source->palette, palette, sizeof(source->palette));

    const uint32_t bases[] = {HUD_TEXT_STRINGS_ONE, HUD_TEXT_STRINGS_TWO};
    unsigned selected = 0;
    for (unsigned list = 0; list < 2; ++list) {
        const unsigned entries = source->entries[list];
        if (!entries) continue;
        const uint8_t *strings = resolve(bases[list], entries * HUD_TEXT_STRING_BYTES);
        if (!strings) return;
        for (unsigned index = 0; index < entries; ++index) {
            const uint8_t *line = strings + index * HUD_TEXT_STRING_BYTES;
            unsigned font = 0;
            if (line[0] == '~' && (line[1] == 'f' || line[1] == 'F')) {
                const int code = (int8_t)line[2] - '0';
                if (code > 0) font = (unsigned)code < count ? (unsigned)code : count - 1;
            }
            selected |= 1u << font;
        }
    }
    for (unsigned index = 0; index < count; ++index) {
        uint32_t guest;
        if (!(selected & (1u << index)) || !read_word(resolve, HUD_FONT_LIST + 4 * index, &guest)) continue;
        bool seen = false;
        for (unsigned entry = 0; entry < source->font_count; ++entry)
            seen |= source->fonts[entry].guest == guest;
        if (!seen && capture_hud_font(&source->fonts[source->font_count], resolve, guest)) ++source->font_count;
    }
}

static unsigned span_page_slot(uint32_t page_number)
{
    return (page_number ^ (page_number >> 7)) & (SCENE_HUD_SPAN_PAGES - 1);
}

// 09.65: the HUD state lies in a few groups of neighbouring pages. Whole private pages let the translations on CPU2 use it
// like ordinary memory (race_tick.c worker_begin_job); everything else keeps its packed copy.
static const struct {
    uint16_t first, count;
} hud_page_groups[] = {{0x4b9, 11}, {0x50b, 2}, {0xe22, 1}, {0xe2b, 13}, {0xe98, 7}};

int race_scene_hud_page_slot(uint32_t page)
{
    unsigned slot = 0;
    for (unsigned i = 0; i < sizeof(hud_page_groups) / sizeof(*hud_page_groups); ++i) {
        if (page - hud_page_groups[i].first < hud_page_groups[i].count) return (int)(slot + page - hud_page_groups[i].first);
        slot += hud_page_groups[i].count;
    }
    return -1;
}

// Offset of the range inside the private pages, copied from the game on the first use of each page; -1: not in a group.
static int capture_pages(RaceSceneHud *hud, RaceSceneResolve *resolve, uint32_t guest, size_t size)
{
    const uint32_t first = guest >> 12, last = (uint32_t)(guest + size - 1) >> 12;
    const int slot = race_scene_hud_page_slot(first), end = race_scene_hud_page_slot(last);
    if (slot < 0 || end - slot != (int)(last - first)) return -1;
    for (uint32_t page = first; page <= last; ++page) {
        const unsigned index = (unsigned)slot + page - first;
        if (hud->page_copied[index]) continue;
        const void *live = resolve(page << 12, 4096);
        if (!live) return -1;
        memcpy(hud->bytes + SCENE_HUD_BYTES + index * 4096, live, 4096);
        hud->page_copied[index] = true;
    }
    return SCENE_HUD_BYTES + slot * 4096 + (int)(guest & 4095);
}

static bool capture(RaceSceneHud *hud, RaceSceneResolve *resolve, uint32_t guest, size_t size)
{
    if (!size) return true;
    if (hud->count >= SCENE_HUD_SPANS || size - 1 > UINT32_MAX - guest) return false;
    const int paged = capture_pages(hud, resolve, guest, size);
    const unsigned offset = paged >= 0 ? (unsigned)paged : (hud->used + 7) & ~7u;
    if (paged < 0) {
        if (offset > SCENE_HUD_BYTES || size > SCENE_HUD_BYTES - offset) return false;
        const void *live = resolve(guest, size);
        if (!live) return false;
        memcpy(hud->bytes + offset, live, size);
    }
    const uint64_t candidate = UINT64_C(1) << hud->count;
    const uint32_t last = (guest + size - 1) >> 12;
    for (uint32_t page = guest >> 12; page <= last; ++page)
        hud->span_pages[span_page_slot(page)] |= candidate;
    hud->spans[hud->count++] = (RaceSceneHudSpan){guest, size, offset};
    if (paged < 0) hud->used = offset + size;
    return true;
}

static bool output(RaceSceneHud *hud, RaceSceneResolve *resolve, uint32_t guest, unsigned size, uint32_t value)
{
    if (hud->output_count >= SCENE_HUD_OUTPUTS) return false;
    uint8_t *live = resolve(guest, size);
    if (!live) return false;
    hud->outputs[hud->output_count++] = (RaceSceneHudOutput){guest, size, value, live};
    return true;
}

static bool range_overlaps(uint32_t a, unsigned a_size, uint32_t b, unsigned b_size)
{
    return (uint64_t)a + a_size > b && (uint64_t)b + b_size > a;
}

static bool capture_texture_scroll(RaceSceneHud *hud, RaceSceneResolve *resolve, uint32_t address)
{
    enum { STATE_BYTES = 0x24, TIME_OFFSET = 0x14 };
    RaceSceneHudScroll *scroll = &hud->scroll;
    *scroll = (RaceSceneHudScroll){.state = address};
    const uint8_t *state = address ? resolve(address, STATE_BYTES) : NULL;
    const void *delta_data = resolve(SCENE_HUD_FRAME_DELTA, sizeof(double));
    uint32_t zero;
    if (!state || !delta_data || !read_word(resolve, SCENE_HUD_SCROLL_ZERO, &zero) || zero
        || !capture(hud, resolve, address, STATE_BYTES)) return false;
    float period;
    memcpy(&period, state + 0x10, sizeof(period));
    memcpy(&scroll->remaining, state + TIME_OFFSET, sizeof(scroll->remaining));
    double delta;
    memcpy(&delta, delta_data, sizeof(delta));
    if (!isfinite(period) || !(period > 0) || !isfinite(scroll->remaining) || !isfinite(delta)) return false;
    scroll->remaining = (float)((double)scroll->remaining - delta);
    scroll->live_remaining = resolve(address + TIME_OFFSET, sizeof(scroll->remaining));
    if (!scroll->live_remaining) return false;
    unsigned advance = 0;
    while (scroll->remaining < 0 && advance < SCENE_HUD_SCROLL_LIMIT) {
        scroll->remaining += period;
        ++advance;
    }
    if (!isfinite(scroll->remaining) || scroll->remaining < 0) return false;
    memcpy(&scroll->destination, state + 4, sizeof(scroll->destination));
    int16_t changed;
    memcpy(&changed, state + 0x18, sizeof(changed));
    if (!scroll->destination || !advance || changed <= 0) return true;
    int16_t steps;
    uint32_t palette, destinations;
    memcpy(&steps, state + 0x0c, sizeof(steps));
    memcpy(&palette, state + 8, sizeof(palette));
    memcpy(&destinations, state + 0x1c, sizeof(destinations));
    memcpy(&scroll->indices, state + 0x20, sizeof(scroll->indices));
    if (steps <= 0 || steps > SCENE_HUD_SCROLL_LIMIT || changed > SCENE_HUD_SCROLL_LIMIT
        || !palette || !destinations || !scroll->indices) return false;
    scroll->index_count = changed;
    const uint8_t *targets = resolve(destinations, changed);
    const uint8_t *values = resolve(palette, steps * sizeof(uint16_t));
    scroll->live_indices = resolve(scroll->indices, changed);
    if (!targets || !values || !scroll->live_indices) return false;
    for (unsigned index = 0; index < (unsigned)changed; ++index)
        if (targets[index] >= scroll->destination_count) scroll->destination_count = targets[index] + 1;
    const unsigned destination_bytes = scroll->destination_count * sizeof(uint16_t);
    scroll->live_destination = resolve(scroll->destination, destination_bytes);
    if (!scroll->live_destination
        || range_overlaps(scroll->indices, changed, scroll->destination, destination_bytes)
        || range_overlaps(scroll->indices, changed, address, STATE_BYTES)
        || range_overlaps(scroll->indices, changed, destinations, changed)
        || range_overlaps(scroll->indices, changed, palette, steps * sizeof(uint16_t))
        || range_overlaps(scroll->destination, destination_bytes, address, STATE_BYTES)
        || range_overlaps(scroll->destination, destination_bytes, destinations, changed)
        || range_overlaps(scroll->destination, destination_bytes, palette, steps * sizeof(uint16_t))) return false;
    memcpy(scroll->next_destination, scroll->live_destination, destination_bytes);
    for (unsigned index = 0; index < (unsigned)changed; ++index) {
        const unsigned next = (scroll->live_indices[index] + advance) % steps;
        scroll->next_indices[index] = next;
        memcpy(&scroll->next_destination[targets[index]], values + next * sizeof(uint16_t), sizeof(uint16_t));
    }
    return capture(hud, resolve, palette, steps * sizeof(uint16_t))
        && capture(hud, resolve, destinations, changed)
        && capture(hud, resolve, scroll->indices, changed)
        && capture(hud, resolve, scroll->destination, destination_bytes);
}

bool race_scene_hud_capture(RaceSceneHud *hud, RaceSceneResolve *resolve)
{
    uint32_t mode, flags, mask, paused, timed_message, scroll, temp, sprites, text1, text2, dots, ready, seed;
    hud->used = hud->count = hud->output_count = 0;
    memset(hud->span_pages, 0, sizeof(hud->span_pages));
    memset(hud->page_copied, 0, sizeof(hud->page_copied));
    hud->map.available = false;
    hud->text.font_count = 0;
#define HUD_READ(address, value, supported) \
    if (!read_word(resolve, address, &value) || !(supported)) { hud->rejected_at = address; return false; }
    HUD_READ(SCENE_HUD_MODE, mode, mode <= 1)
    HUD_READ(SCENE_HUD_FLAGS, flags, true)
    HUD_READ(SCENE_HUD_DRAW_MASK, mask, true)
    HUD_READ(SCENE_HUD_PAUSED, paused, !paused)
    HUD_READ(SCENE_HUD_TIMED_MESSAGE, timed_message, true)
    HUD_READ(SCENE_HUD_SCROLL, scroll, scroll != 0)
    HUD_READ(SCENE_HUD_TEMP_SPRITES, temp, !temp)
    HUD_READ(SCENE_HUD_SPRITE_COUNT, sprites, sprites <= 400)
    HUD_READ(SCENE_HUD_TEXT_ONE, text1, text1 <= 128)
    HUD_READ(SCENE_HUD_TEXT_TWO, text2, text2 <= 32)
    HUD_READ(SCENE_HUD_DOTS, dots, dots <= SCENE_HUD_MAP_DOTS)
    HUD_READ(SCENE_HUD_RNG_READY, ready, (ready & 0xff) != 0)
    HUD_READ(SCENE_HUD_RNG, seed, true)
#undef HUD_READ
    float remaining;
    memcpy(&remaining, &timed_message, sizeof(remaining));
    if (!isfinite(remaining) || remaining > 0) {
        hud->rejected_at = SCENE_HUD_TIMED_MESSAGE;
        return false;
    }
    if (!capture_texture_scroll(hud, resolve, scroll)) {
        hud->rejected_at = SCENE_HUD_SCROLL;
        return false;
    }
    hud->rejected_at = 0;

    const bool main_hud = !(flags & 0x200) || !mode || (mask & 0x1100) != 0x1100;
    const bool draw_dots_or_text = main_hud && (dots || text1);
    // The normal nonpaused map draw advances the RNG twice even when it
    // was entered solely to draw text. The timed-message RNG is excluded.
    if (draw_dots_or_text) {
        seed = seed * UINT32_C(0x41c64e6d) + UINT32_C(0x3039);
        seed = seed * UINT32_C(0x41c64e6d) + UINT32_C(0x3039);
    }
    return capture(hud, resolve, SCENE_HUD_MODE, 12)
        && capture(hud, resolve, SCENE_HUD_DRAW_MASK, 4)
        && capture(hud, resolve, SCENE_HUD_PAUSED, 4)
        && capture(hud, resolve, SCENE_HUD_TIMED_MESSAGE, 4)
        && capture(hud, resolve, SCENE_HUD_SCROLL, 4)
        && capture(hud, resolve, SCENE_HUD_SPRITE_DISABLED, 4)
        && capture(hud, resolve, SCENE_HUD_SPRITE_COUNT, 4)
        && capture(hud, resolve, SCENE_HUD_SPRITES, sprites * 32)
        && capture(hud, resolve, SCENE_HUD_TEXT_ONE, 4)
        && capture(hud, resolve, SCENE_HUD_TEXT_TWO, 8)
        && capture(hud, resolve, HUD_TEXT_STRINGS_ONE, text1 * HUD_TEXT_STRING_BYTES)
        && capture(hud, resolve, 0x00e2b480, text1 * 4)
        && capture(hud, resolve, 0x00e34860, text1 * 4)
        && capture(hud, resolve, 0x00e2b680, text1 * 16)
        && capture(hud, resolve, 0x00e2be7c, text1 ? (text1 + 1) * 4 : 0)
        && capture(hud, resolve, HUD_TEXT_STRINGS_TWO, text2 * HUD_TEXT_STRING_BYTES)
        && capture(hud, resolve, 0x00e343a0, text2 * 4)
        && capture(hud, resolve, 0x00e34660, text2 * 4)
        && capture(hud, resolve, SCENE_HUD_DOTS, 4)
        && capture(hud, resolve, HUD_MAP_POINTS, dots * 4)
        && capture(hud, resolve, HUD_MAP_CLASSES, dots)
        && capture(hud, resolve, 0x00e9a4a0, 20 * 12)
        && capture(hud, resolve, 0x0050ca04, 8)
        && capture(hud, resolve, SCENE_HUD_RNG, 8)
        && capture(hud, resolve, SCENE_HUD_TEMP_SPRITES, 4)
        && capture(hud, resolve, SCENE_HUD_PROJECTED, 4)
        && capture(hud, resolve, SCENE_HUD_DIRTY_RECT_COUNT, 2)
        && capture(hud, resolve, SCENE_HUD_DIRTY_RECTS, SCENE_HUD_DIRTY_RECT_LIMIT * 4 * sizeof(uint16_t))
        // The text and minimap draw calls share this renderer scratch with
        // the sprite pass. Their resets belong to the same image as its quads.
        && capture(hud, resolve, SCENE_HUD_SPRITE_VIEWPORT, 6 * 4)
        && capture(hud, resolve, SCENE_HUD_SPRITE_TINT, 4)
        && capture(hud, resolve, SCENE_HUD_SPRITE_MODE, 4)
        && capture(hud, resolve, SCENE_HUD_DRAW_STATE, 0x44)
        && capture(hud, resolve, SCENE_HUD_FRAME_DELTA, 8)
        && capture(hud, resolve, 0x0050c090, 0x50)
        // The text and minimap glyph producers share per-string glyph
        // bounds and active font assignments.
        && capture(hud, resolve, 0x00e996fc, 0x48)
        && capture(hud, resolve, 0x00e99750, 0x1c)
        && capture(hud, resolve, 0x00e37530, 16)
        && output(hud, resolve, SCENE_HUD_RNG, 4, seed)
        && output(hud, resolve, SCENE_HUD_DOTS, 4, draw_dots_or_text ? 0 : dots)
        && output(hud, resolve, SCENE_HUD_TEXT_ONE, 4, draw_dots_or_text ? 0 : text1)
        && output(hud, resolve, SCENE_HUD_TEXT_TWO, 4, main_hud ? 0 : text2)
        && output(hud, resolve, SCENE_HUD_DIRTY_RECT_COUNT, 2, 0);
}

void race_scene_hud_capture_native(RaceSceneHud *hud, RaceSceneResolve *resolve, bool map, bool text)
{
    const uint32_t *dots = map ? race_scene_hud_at(hud, SCENE_HUD_DOTS, sizeof(*dots), NULL) : NULL;
    if (dots) capture_map_source(&hud->map, resolve, *dots);
    if (text) {
        const uint32_t *first = race_scene_hud_at(hud, SCENE_HUD_TEXT_ONE, sizeof(*first), NULL);
        const uint32_t *second = race_scene_hud_at(hud, SCENE_HUD_TEXT_TWO, sizeof(*second), NULL);
        if (first && second) capture_text_source(&hud->text, resolve, *first, *second);
    }
}

bool race_scene_view_capture_renderer(RaceSceneHud *hud, RaceSceneResolve *resolve, uint32_t viewport)
{
    enum {
        VIEW_CAMERA = 0x00df7f2c, VIEW_CAMERA_CLIP = 0x48,
        VIEW_MATRIX_FLAGS = 0x004c3b98, VIEWPORT_CAMERA = 0x004c7cdc,
        VIEW_CLIP_STREAMS = 0x00deb110, VIEW_MESH_POINTS = 0x00debce8,
        VIEW_DRAW_SETTINGS = 0x00df7ce8, VIEW_STATS_EXPORT = 0x00e229a0,
        VIEW_DRAW_CACHE = 0x00ecc424, PRIMARY_VIEWPORT = 0x00dfb040, VIEWPORT_BYTES = 0x16c,
    };
    uint32_t camera, clip;
    if (!read_word(resolve, VIEW_CAMERA, &camera) || !camera || camera > UINT32_MAX - VIEW_CAMERA_CLIP
        || !read_word(resolve, camera + VIEW_CAMERA_CLIP, &clip) || !clip) return false;
    // The track builder, its model-queue consumer and the viewport epilogue
    // update these render fields after the game publishes the current camera.
    return capture(hud, resolve, VIEW_MATRIX_FLAGS, 0x90)
        && capture(hud, resolve, VIEWPORT_CAMERA, sizeof(uint32_t))
        && capture(hud, resolve, VIEW_CLIP_STREAMS, 0x28)
        && capture(hud, resolve, VIEW_MESH_POINTS, 2048 * 12)
        && capture(hud, resolve, VIEW_DRAW_SETTINGS, 0x250)
        && capture(hud, resolve, VIEW_STATS_EXPORT, 0x14)
        && capture(hud, resolve, VIEW_DRAW_CACHE, 0x98)
        && (viewport == PRIMARY_VIEWPORT || capture(hud, resolve, PRIMARY_VIEWPORT, VIEWPORT_BYTES))
        && capture(hud, resolve, camera + VIEW_CAMERA_CLIP, sizeof(clip))
        && capture(hud, resolve, clip, 3 * sizeof(uint32_t));
}

bool race_scene_view_capture_geometry(RaceSceneHud *hud, RaceSceneResolve *resolve, uint32_t guest, size_t bytes)
{
    for (unsigned index = 0; index < hud->count; ++index) {
        const RaceSceneHudSpan *span = &hud->spans[index];
        const uint32_t offset = guest - span->guest;
        if (offset < span->bytes && bytes <= span->bytes - offset) return true;
        if (range_overlaps(guest, bytes, span->guest, span->bytes)) return false;
    }
    return capture(hud, resolve, guest, bytes);
}

void *race_scene_hud_at(RaceSceneHud *hud, uint32_t guest, size_t size, RaceSceneScalarBinding *binding)
{
    // The early world looks up mesh operands here before trying the model
    // catalog. Reject pages without HUD data without visiting every span.
    uint64_t candidates = hud->span_pages[span_page_slot(guest >> 12)];
    while (candidates) {
        const unsigned index = (unsigned)__builtin_ctzll(candidates);
        candidates &= candidates - 1;
        const RaceSceneHudSpan *span = &hud->spans[index];
        const uint32_t offset = guest - span->guest;
        if (offset < span->bytes && size <= span->bytes - offset) {
            if (binding) *binding = (RaceSceneScalarBinding){span->guest, span->bytes, hud->bytes + span->offset};
            return hud->bytes + span->offset + offset;
        }
    }
    return NULL;
}

void race_scene_hud_publish(const RaceSceneHud *hud)
{
    for (unsigned index = 0; index < hud->output_count; ++index) {
        const RaceSceneHudOutput *value = &hud->outputs[index];
        memcpy(value->live, &value->value, value->size);
    }
    const RaceSceneHudScroll *scroll = &hud->scroll;
    memcpy(scroll->live_remaining, &scroll->remaining, sizeof(scroll->remaining));
    if (scroll->index_count) {
        memcpy(scroll->live_indices, scroll->next_indices, scroll->index_count);
        memcpy(scroll->live_destination, scroll->next_destination, scroll->destination_count * sizeof(uint16_t));
    }
}

bool race_scene_hud_validated(RaceSceneHud *hud)
{
    for (unsigned index = 0; index < hud->output_count; ++index) {
        const RaceSceneHudOutput *value = &hud->outputs[index];
        const void *rendered = race_scene_hud_at(hud, value->guest, value->size, NULL);
        if (!rendered || memcmp(rendered, &value->value, value->size)) return false;
    }
    const RaceSceneHudScroll *scroll = &hud->scroll;
    const void *remaining = race_scene_hud_at(hud, scroll->state + 0x14, sizeof(scroll->remaining), NULL);
    if (!remaining || memcmp(remaining, &scroll->remaining, sizeof(scroll->remaining))) return false;
    if (scroll->index_count) {
        const size_t destination_bytes = scroll->destination_count * sizeof(uint16_t);
        const void *indices = race_scene_hud_at(hud, scroll->indices, scroll->index_count, NULL);
        const void *target = race_scene_hud_at(hud, scroll->destination, destination_bytes, NULL);
        if (!indices || !target || memcmp(indices, scroll->next_indices, scroll->index_count)
            || memcmp(target, scroll->next_destination, destination_bytes)) return false;
    }
    return true;
}

enum {
    HUD_OPAQUE_COUNT = 0x006930c8, HUD_OPAQUE_ENTRIES = 0x005330c0, HUD_OPAQUE_CURSORS = 0x00deb0f0,
    HUD_OPAQUE_XYZ = 0x009630d0, HUD_OPAQUE_UV = 0x00a530d8, HUD_OPAQUE_RGBA = 0x005430c8,
    HUD_FACE_LIMIT = 1024, HUD_CURSOR_LIMIT = 0x14000, HUD_CURSOR_RESERVE = 80,
    HUD_GLYPH_FLAGS = 0x2e,
};

typedef struct {
    int16_t x, y;
} HudMapPoint;

typedef struct {
    int16_t left, top, right, bottom;
    float u0, v0, u1, v1;
    uint32_t material;
    float rgba[4];
} HudGlyphQuad;

typedef struct {
    uint32_t *count, *cursors, *faces;
    float *xyz, *uv, *rgba;
} HudGlyphList;

static uint32_t next_hud_random(uint32_t seed)
{
    return seed * UINT32_C(0x41c64e6d) + UINT32_C(0x3039);
}

static float hud_map_pulse(uint32_t random)
{
    if (random == UINT32_C(0x80000000)) random = 0;
    else if (random > UINT32_C(0x80000000)) random = 0u - random;
    return (float)(0.5 + (double)random * 0x1p-32);
}

static uint8_t hud_map_alpha(float opacity, float pulse)
{
    return (uint8_t)((double)opacity * pulse * 255.0);
}

static void hud_text_color(float *destination, const uint8_t rgba[4])
{
    // GOG's 44e290 uses the single-precision reciprocal at 4acca0.
    for (unsigned channel = 0; channel < 4; ++channel)
        destination[channel] = rgba[channel] * 0x1.010102p-8f;
}

static bool glyph_quad(int x, int y, const RaceSceneHudMapGlyph *glyph, const float rgba[4],
    int scale, bool flip_uv, const int32_t *clip, int16_t bounds[8], HudGlyphQuad *quad, bool *visible)
{
    const int left = x - glyph->x_offset;
    const int top = y - glyph->y_offset;
    const int right = left + glyph->width, bottom = top + glyph->height;
    if (left < -1024 || top < -1024 || right > 1024 || bottom > 1024) return false;
    const bool first = bounds[2] > bounds[6];
    if (first || left * 2 < bounds[0]) bounds[0] = left * 2;
    if (first || top * 2 < bounds[2]) bounds[2] = top * 2;
    if (first || right * 2 > bounds[4]) bounds[4] = right * 2;
    if (first || bottom * 2 > bounds[6]) bounds[6] = bottom * 2;

    *quad = (HudGlyphQuad){.left = left * scale, .top = top * scale,
        .right = right * scale, .bottom = bottom * scale, .material = glyph->material,
        .u0 = glyph->u / 64.0f, .v0 = glyph->v / 128.0f,
        .u1 = (glyph->u + glyph->width) / 64.0f, .v1 = (glyph->v + glyph->height) / 128.0f};
    memcpy(quad->rgba, rgba, sizeof(quad->rgba));
    *visible = !clip || !(quad->left > clip[2] || quad->top > clip[3]
        || quad->right < clip[0] || quad->bottom < clip[1]);
    if (!*visible) return true;
    if (clip && (quad->left < clip[0] || quad->top < clip[1] || quad->right > clip[2] || quad->bottom > clip[3]))
        return false;
    if (flip_uv) {
        const float u = quad->u0, v = quad->v0;
        quad->u0 = quad->u1;
        quad->v0 = quad->v1;
        quad->u1 = u;
        quad->v1 = v;
    }
    return true;
}

static bool glyph_list(RaceSceneResolve *write, unsigned quads, HudGlyphList *list)
{
    *list = (HudGlyphList){.count = write(HUD_OPAQUE_COUNT, sizeof(uint32_t)),
        .cursors = write(HUD_OPAQUE_CURSORS, 3 * sizeof(uint32_t))};
    if (!list->count || !list->cursors || *list->count >= HUD_FACE_LIMIT
        || quads > HUD_FACE_LIMIT - *list->count) return false;
    const unsigned tail = 4 * (quads - 1);
    for (unsigned stream = 0; stream < 3; ++stream) {
        if (list->cursors[stream] > HUD_CURSOR_LIMIT - HUD_CURSOR_RESERVE - tail) return false;
    }
    list->faces = write(HUD_OPAQUE_ENTRIES + *list->count * 64, quads * 64);
    list->xyz = write(HUD_OPAQUE_XYZ + list->cursors[0] * 12, 4 * quads * 12);
    list->uv = write(HUD_OPAQUE_UV + list->cursors[1] * 8, 4 * quads * 8);
    list->rgba = write(HUD_OPAQUE_RGBA + list->cursors[2] * 16, 4 * quads * 16);
    return list->faces && list->xyz && list->uv && list->rgba;
}

static void write_glyph_list(HudGlyphList *list, const HudGlyphQuad *quads, unsigned count, float near_plane)
{
    uint32_t depth;
    memcpy(&depth, &near_plane, sizeof(depth));
    for (unsigned index = 0; index < count; ++index) {
        const HudGlyphQuad *quad = &quads[index];
        uint32_t *face = list->faces + index * 16;
        const unsigned vertex = 4 * index;
        const uint32_t header[9] = {HUD_GLYPH_FLAGS, 1, 4, face[3],
            HUD_OPAQUE_XYZ + (list->cursors[0] + vertex) * 12,
            HUD_OPAQUE_UV + (list->cursors[1] + vertex) * 8,
            HUD_OPAQUE_RGBA + (list->cursors[2] + vertex) * 16, quad->material, 0};
        memcpy(face, header, sizeof(header));
        face[13] = depth;
        face[14] = face[15] = 0;
        const float xyz[4][3] = {{quad->left, quad->top, near_plane}, {quad->left, quad->bottom, near_plane},
            {quad->right, quad->bottom, near_plane}, {quad->right, quad->top, near_plane}};
        const float uv[4][2] = {{quad->u0, quad->v0}, {quad->u0, quad->v1},
            {quad->u1, quad->v1}, {quad->u1, quad->v0}};
        memcpy(list->xyz + 3 * vertex, xyz, sizeof(xyz));
        memcpy(list->uv + 2 * vertex, uv, sizeof(uv));
        for (unsigned corner = 0; corner < 4; ++corner)
            memcpy(list->rgba + 4 * (vertex + corner), quad->rgba, sizeof(quad->rgba));
    }
    for (unsigned stream = 0; stream < 3; ++stream) list->cursors[stream] += 4 * count;
    *list->count += count;
}

bool race_scene_hud_native_map(RaceSceneHud *hud, RaceSceneResolve *write, RaceSceneHudMapResult *result)
{
    const RaceSceneHudMapSource *map = &hud->map;
    uint32_t *dots = race_scene_hud_at(hud, SCENE_HUD_DOTS, sizeof(*dots), NULL);
    uint32_t *seed = race_scene_hud_at(hud, SCENE_HUD_RNG, sizeof(*seed), NULL);
    if (!map->available || !dots || !seed || *dots != map->dots || *dots > SCENE_HUD_MAP_DOTS) return false;
    const uint32_t first_random = next_hud_random(*seed), second_random = next_hud_random(first_random);
    if (!*dots) {
        *seed = second_random;
        *result = (RaceSceneHudMapResult){0};
        return true;
    }

    const HudMapPoint *points = race_scene_hud_at(hud, HUD_MAP_POINTS, *dots * sizeof(*points), NULL);
    const uint8_t *classes = race_scene_hud_at(hud, HUD_MAP_CLASSES, *dots, NULL);
    const uint8_t *half = race_scene_hud_at(hud, HUD_GLYPH_HALF, 1, NULL);
    const uint8_t *clipping = race_scene_hud_at(hud, HUD_GLYPH_CLIPPING, 1, NULL);
    const uint32_t *font_mode = race_scene_hud_at(hud, HUD_FONT_MODE, sizeof(*font_mode), NULL);
    int16_t *live_bounds = race_scene_hud_at(hud, HUD_GLYPH_BOUNDS, 4 * sizeof(uint32_t), NULL);
    if (!points || !classes || !half || !clipping || !font_mode || !live_bounds) return false;
    const int32_t *clip = *clipping ? race_scene_hud_at(hud, HUD_GLYPH_CLIP, 4 * sizeof(*clip), NULL) : NULL;
    if (*clipping && (!clip || clip[0] > clip[2] || clip[1] > clip[3])) return false;
    int16_t bounds[8];
    memcpy(bounds, live_bounds, sizeof(bounds));

    const uint8_t base_alpha = hud_map_alpha(map->opacity, 1.0f);
    const uint8_t player_alpha = hud_map_alpha(map->opacity, hud_map_pulse(first_random));
    const uint8_t flash_alpha = hud_map_alpha(map->opacity, hud_map_pulse(second_random));
    uint8_t tint[4] = {0, 255, 0, player_alpha};
    float applied_color[4];
    hud_text_color(applied_color, tint);
    unsigned previous_class = 0, quads = 0;
    const RaceSceneHudMapGlyph *glyph = &map->dot;
    HudGlyphQuad quad[SCENE_HUD_MAP_DOTS];
    for (unsigned index = 0; index < *dots; ++index) {
        const unsigned kind = classes[index];
        if (kind > 4) return false;
        if (kind != previous_class) {
            if (kind == 1) memcpy(tint, (const uint8_t[]){0, 255, 255, base_alpha}, sizeof(tint));
            else if (kind == 2) memcpy(tint, (const uint8_t[]){255, 0, 0, flash_alpha}, sizeof(tint));  // port: red instead of yellow
            else {
                glyph = &map->cross;
                if (!glyph->material) return false;
                if (kind == 3) memcpy(tint, (const uint8_t[]){0, 0, 255, base_alpha}, sizeof(tint));
                else memcpy(tint, (const uint8_t[]){100, 255, 100, flash_alpha}, sizeof(tint));
            }
            previous_class = kind;
            hud_text_color(applied_color, tint);
        }
        bool visible;
        const int x = points[index].x - glyph->width / 2;
        const int y = points[index].y + glyph->height / 2;
        if (!glyph_quad(x, y, glyph, applied_color, *half ? 1 : 2, *font_mode == 0xbf, clip,
            bounds, &quad[quads], &visible)) return false;
        quads += visible;
    }

    uint32_t *current_font = race_scene_hud_at(hud, HUD_FONT_CURRENT, 4, NULL);
    uint32_t *material = race_scene_hud_at(hud, HUD_GLYPH_MATERIAL, 4, NULL);
    uint32_t *material_active = race_scene_hud_at(hud, HUD_FONT_MATERIAL_ACTIVE, 4, NULL);
    int32_t *metrics = race_scene_hud_at(hud, HUD_GLYPH_METRICS, 5 * sizeof(*metrics), NULL);
    int32_t *glyph_x = race_scene_hud_at(hud, HUD_GLYPH_X, sizeof(*glyph_x), NULL);
    int32_t *spacing = race_scene_hud_at(hud, HUD_GLYPH_SPACING, sizeof(*spacing), NULL);
    uint32_t *color_set = race_scene_hud_at(hud, HUD_GLYPH_COLOR_SET, sizeof(*color_set), NULL);
    float *color = race_scene_hud_at(hud, HUD_GLYPH_COLOR, 4 * sizeof(*color), NULL);
    uint8_t *live_tint = race_scene_hud_at(hud, SCENE_HUD_SPRITE_TINT, sizeof(tint), NULL);
    HudGlyphList list;
    if (!current_font || !material || !material_active || !metrics || !glyph_x || !spacing || !color_set
        || !color || !live_tint || (quads && !glyph_list(write, quads, &list))) return false;

    if (quads) write_glyph_list(&list, quad, quads, map->near_plane);
    *current_font = map->font;
    *material = glyph->material;
    *material_active = 1;
    const int32_t next_metrics[5] = {glyph->v, glyph->u, glyph->height, glyph->y_offset, glyph->width};
    memcpy(metrics, next_metrics, sizeof(next_metrics));
    *glyph_x = glyph->x_offset;
    *spacing = glyph->spacing;
    *color_set = 1;
    hud_text_color(color, tint);
    memcpy(live_tint, tint, sizeof(tint));
    memcpy(live_bounds, bounds, sizeof(bounds));
    *result = (RaceSceneHudMapResult){.eax = *dots, .quads = quads};
    *dots = 0;
    *seed = second_random;
    return true;
}

static const RaceSceneHudFontGlyph *text_glyph(const RaceSceneHudFont *font, unsigned letter)
{
    if (letter == '_') letter = ' ';
    if (font->uppercase_only && letter >= 'a' && letter <= 'z') letter += 'A' - 'a';
    return letter >= font->first && letter <= font->last ? &font->glyphs[letter - font->first] : NULL;
}

static int text_line_width(const RaceSceneHudFont *font, const uint8_t *text, const uint8_t *end)
{
    int width = 0;
    while (text < end) {
        unsigned letter = *text++;
        if (letter == '~') {
            if (text == end || *text == 'n') break;
            letter = *text++;
            if (letter != '~') continue;
        }
        const RaceSceneHudFontGlyph *glyph = text_glyph(font, letter);
        if (glyph) width += glyph->advance;
    }
    return width;
}

static const uint8_t *text_at(RaceSceneHud *hud, uint32_t guest, unsigned *available)
{
    const uint32_t bases[] = {HUD_TEXT_STRINGS_ONE, HUD_TEXT_STRINGS_TWO};
    for (unsigned list = 0; list < 2; ++list) {
        const uint32_t offset = guest - bases[list];
        if (offset >= hud->text.entries[list] * HUD_TEXT_STRING_BYTES) continue;
        *available = HUD_TEXT_STRING_BYTES - offset % HUD_TEXT_STRING_BYTES;
        return race_scene_hud_at(hud, guest, *available, NULL);
    }
    return NULL;
}

const char *race_scene_hud_text_reject_name(RaceSceneHudTextReject reason)
{
    static const char *const names[HUD_TEXT_REJECT_COUNT] = {
        [HUD_TEXT_REJECT_PAGE] = "page", [HUD_TEXT_REJECT_FONT] = "font",
        [HUD_TEXT_REJECT_MATERIAL] = "material", [HUD_TEXT_REJECT_ADDRESS] = "address",
        [HUD_TEXT_REJECT_STRING] = "string", [HUD_TEXT_REJECT_BINDING] = "binding",
        [HUD_TEXT_REJECT_ALTERNATE] = "alternate", [HUD_TEXT_REJECT_LINES] = "lines",
        [HUD_TEXT_REJECT_CLIP] = "clip", [HUD_TEXT_REJECT_COLOR] = "color",
        [HUD_TEXT_REJECT_STYLE] = "style", [HUD_TEXT_REJECT_CHAR] = "character",
        [HUD_TEXT_REJECT_METRICS] = "metrics", [HUD_TEXT_REJECT_GEOMETRY] = "geometry",
        [HUD_TEXT_REJECT_LIST] = "list",
    };
    return (unsigned)reason < HUD_TEXT_REJECT_COUNT ? names[reason] : "unknown";
}

static bool reject_text(RaceSceneHud *hud, RaceSceneHudTextReject reason, uint32_t detail)
{
    ++hud->text_rejected[reason];
    hud->text_rejected_detail[reason] = detail;
    return false;
}

enum { HUD_TEXT_QUADS = 512 };

typedef struct {
    HudGlyphQuad quads[HUD_TEXT_QUADS];
    int16_t bounds[8];
    unsigned count;
    int scale;
    const int32_t *clip;
} HudTextDraw;

static bool append_text_glyph(RaceSceneHud *hud, HudTextDraw *draw, int x, int y,
    const RaceSceneHudMapGlyph *glyph, const float rgba[4], unsigned letter)
{
    if (draw->count >= HUD_TEXT_QUADS) return reject_text(hud, HUD_TEXT_REJECT_LIST, draw->count);
    bool visible;
    if (!glyph_quad(x, y, glyph, rgba, draw->scale, false, draw->clip, draw->bounds,
        &draw->quads[draw->count], &visible)) return reject_text(hud, HUD_TEXT_REJECT_GEOMETRY, letter);
    draw->count += visible;
    return true;
}

static bool append_text_shadow(RaceSceneHud *hud, HudTextDraw *draw, int x, int y,
    const RaceSceneHudMapGlyph *glyph, uint8_t alpha, unsigned letter, bool outline)
{
    // DrawString's outline order is observable when an edge is blended.
    static const int8_t outline_offset[8][2] = {{-1, -1}, {1, 1}, {1, -1}, {-1, 1},
        {-1, 0}, {1, 0}, {0, -1}, {0, 1}};
    float black[4];
    hud_text_color(black, (const uint8_t[]){0, 0, 0, alpha});
    if (!outline) return append_text_glyph(hud, draw, x + 1, y + 1, glyph, black, letter);
    for (unsigned index = 0; index < sizeof(outline_offset) / sizeof(*outline_offset); ++index) {
        if (!append_text_glyph(hud, draw, x + outline_offset[index][0], y + outline_offset[index][1],
            glyph, black, letter)) return false;
    }
    return true;
}

bool race_scene_hud_native_text(RaceSceneHud *hud, RaceSceneResolve *write, uint32_t guest, uint32_t font_guest,
    int16_t page, RaceSceneHudTextResult *result)
{
    if (page < 0 || page >= SCENE_HUD_FONT_PAGES) return reject_text(hud, HUD_TEXT_REJECT_PAGE, (uint32_t)page);
    const RaceSceneHudFont *font = NULL;
    for (unsigned index = 0; index < hud->text.font_count; ++index) {
        if (hud->text.fonts[index].guest == font_guest) {
            font = &hud->text.fonts[index];
            break;
        }
    }
    if (!font) return reject_text(hud, HUD_TEXT_REJECT_FONT, font_guest);
    if (!font->materials[page]) return reject_text(hud, HUD_TEXT_REJECT_MATERIAL, font_guest + 8 + page * 4);
    unsigned available;
    const uint8_t *text = text_at(hud, guest, &available);
    if (!text) return reject_text(hud, HUD_TEXT_REJECT_ADDRESS, guest);
    const uint8_t *end = memchr(text, 0, available);
    if (!end || end == text) return reject_text(hud, HUD_TEXT_REJECT_STRING, guest);

    const uint32_t *alternate = race_scene_hud_at(hud, HUD_TEXT_ALTERNATE_LINES, sizeof(*alternate), NULL);
    const int32_t *line_limit = race_scene_hud_at(hud, HUD_TEXT_LINE_LIMIT, sizeof(*line_limit), NULL);
    const uint8_t *half = race_scene_hud_at(hud, HUD_GLYPH_HALF, 1, NULL);
    const uint8_t *clipping = race_scene_hud_at(hud, HUD_GLYPH_CLIPPING, 1, NULL);
    uint32_t *font_mode = race_scene_hud_at(hud, HUD_FONT_MODE, sizeof(*font_mode), NULL);
    int16_t *live_bounds = race_scene_hud_at(hud, HUD_GLYPH_BOUNDS, 4 * sizeof(uint32_t), NULL);
    int16_t *cursor = race_scene_hud_at(hud, HUD_TEXT_CURSOR, 2 * sizeof(*cursor), NULL);
    int16_t *advance = race_scene_hud_at(hud, HUD_TEXT_ADVANCE, 2 * sizeof(*advance), NULL);
    uint32_t *material = race_scene_hud_at(hud, HUD_GLYPH_MATERIAL, sizeof(*material), NULL);
    uint32_t *material_active = race_scene_hud_at(hud, HUD_FONT_MATERIAL_ACTIVE, sizeof(*material_active), NULL);
    float *color = race_scene_hud_at(hud, HUD_GLYPH_COLOR, 4 * sizeof(*color), NULL);
    uint8_t *live_tint = race_scene_hud_at(hud, SCENE_HUD_SPRITE_TINT, 4, NULL);
    uint32_t *color_set = race_scene_hud_at(hud, HUD_GLYPH_COLOR_SET, sizeof(*color_set), NULL);
    if (!alternate || !line_limit || !half || !clipping || !font_mode || !live_bounds || !cursor || !advance
        || !material || !material_active || !color || !live_tint || !color_set) {
        const uint32_t missing = (!alternate << 0) | (!line_limit << 1) | (!half << 2) | (!clipping << 3)
            | (!font_mode << 4) | (!live_bounds << 5) | (!cursor << 6) | (!advance << 7) | (!material << 8)
            | (!material_active << 9) | (!color << 10) | (!live_tint << 11) | (!color_set << 12);
        return reject_text(hud, HUD_TEXT_REJECT_BINDING, missing);
    }
    if (*alternate) return reject_text(hud, HUD_TEXT_REJECT_ALTERNATE, *alternate);
    if (*line_limit < 0) return reject_text(hud, HUD_TEXT_REJECT_LINES, (uint32_t)*line_limit);
    const int32_t *clip = *clipping ? race_scene_hud_at(hud, HUD_GLYPH_CLIP, 4 * sizeof(*clip), NULL) : NULL;
    if (*clipping && (!clip || clip[0] > clip[2] || clip[1] > clip[3]))
        return reject_text(hud, HUD_TEXT_REJECT_CLIP, *clipping);

    uint8_t tint[4];
    memcpy(tint, live_tint, sizeof(tint));
    // RenderString applies the pending tint at 42ed2c before it calls this
    // routine. DrawString itself consumes the current float color, even
    // with e99764 clear. Only DrawGlyph's plain style checks that flag.
    float applied_color[4];
    memcpy(applied_color, color, sizeof(applied_color));
    for (unsigned channel = 0; channel < 4; ++channel) {
        if (!(applied_color[channel] >= 0.0f && applied_color[channel] <= 1.0f))
            return reject_text(hud, HUD_TEXT_REJECT_COLOR, channel);
    }
    HudTextDraw draw;
    draw.scale = *half ? 1 : 2;
    draw.clip = clip;
    draw.count = 0;
    memcpy(draw.bounds, live_bounds, sizeof(draw.bounds));
    const int start_x = cursor[0];
    int next_cursor = start_x, x = start_x, y = cursor[1];
    unsigned mode = 0;
    bool new_tint = false, new_color = false, shadow = false, outline = false;
    for (const uint8_t *character = text; character < end;) {
        unsigned letter = *character++;
        mode = letter;
        if (letter == '~') {
            if (character == end) return reject_text(hud, HUD_TEXT_REJECT_STYLE, 0);
            const unsigned style = *character++;
            if (style == 'c' || style == 'r') {
                const int width = text_line_width(font, character, end);
                next_cursor = x = start_x - width / (style == 'c' ? 2 : 1);
                continue;
            }
            if (style == 'n') {
                if (font->line_height <= 0 || font->line_height > 128)
                    return reject_text(hud, HUD_TEXT_REJECT_LINES, (uint32_t)font->line_height);
                next_cursor = x = start_x;
                y += font->line_height;
                continue;
            }
            if (style >= '0' && style <= '9') {
                memcpy(tint, hud->text.palette[style - '0'], 3);
                hud_text_color(applied_color, tint);
                new_tint = new_color = true;
                continue;
            }
            if (style == 's') {
                shadow = !shadow;
                continue;
            }
            if (style == 'o') {
                outline = !outline;
                continue;
            }
            if (style == 'p') {
                shadow = outline = false;
                continue;
            }
            // DrawString skips ~~ even though its width helper treats it
            // as a literal. The draw escape for a visible tilde is ~t.
            if (style == '~') continue;
            if (style != 't') return reject_text(hud, HUD_TEXT_REJECT_STYLE, style);
        }
        if (letter < SCENE_HUD_ASCII_FIRST || letter > SCENE_HUD_ASCII_LAST)
            return reject_text(hud, HUD_TEXT_REJECT_CHAR, letter);
        const RaceSceneHudFontGlyph *glyph = text_glyph(font, letter);
        if (!glyph) continue;
        if (glyph->page == page && glyph->u != -1) {
            if (glyph->width <= 0 || glyph->height <= 0 || glyph->width > 64 || glyph->height > 128
                || glyph->u < 0 || glyph->u > 64 - glyph->width || glyph->v < 0 || glyph->v > 128 - glyph->height)
                return reject_text(hud, HUD_TEXT_REJECT_METRICS, letter);
            const RaceSceneHudMapGlyph geometry = {.material = font->materials[page],
                .x_offset = glyph->x_offset, .y_offset = glyph->y_offset, .width = glyph->width,
                .height = glyph->height, .u = glyph->u, .v = glyph->v};
            if (shadow || outline) {
                if (!append_text_shadow(hud, &draw, x, y, &geometry, tint[3], letter, outline)) return false;
                // 42eb00 restores RGBA after the black quads without
                // changing either the stored tint or the DrawGlyph flag.
                hud_text_color(applied_color, tint);
                new_color = true;
            }
            if (!append_text_glyph(hud, &draw, x, y, &geometry, applied_color, letter)) return false;
        }
        x += glyph->advance;
    }

    HudGlyphList list;
    if (draw.count && !glyph_list(write, draw.count, &list)) return reject_text(hud, HUD_TEXT_REJECT_LIST, draw.count);
    if (draw.count) write_glyph_list(&list, draw.quads, draw.count, hud->text.near_plane);
    *material = font->materials[page];
    *material_active = 1;
    *font_mode = mode;
    cursor[0] = next_cursor;
    advance[0] = x;
    advance[1] = y;
    memcpy(live_bounds, draw.bounds, sizeof(draw.bounds));
    if (new_tint) {
        memcpy(live_tint, tint, sizeof(tint));
        *color_set = 0;
    }
    if (new_color) memcpy(color, applied_color, sizeof(applied_color));
    *result = (RaceSceneHudTextResult){.eax = (uint32_t)(end - text), .quads = draw.count};
    return true;
}
