#ifndef RACE_SCENE_HUD_H
#define RACE_SCENE_HUD_H

#include "race_scene_model.h"

enum { SCENE_HUD_SPANS = 64, SCENE_HUD_SPAN_PAGES = 128, SCENE_HUD_BYTES = 48 * 1024, SCENE_HUD_PAGES = 34, SCENE_HUD_OUTPUTS = 6,
    SCENE_HUD_SCROLL_LIMIT = 256, SCENE_HUD_MAP_DOTS = 190, SCENE_HUD_FONTS = 7,
    SCENE_HUD_FONT_PAGES = 20, SCENE_HUD_ASCII_FIRST = 32, SCENE_HUD_ASCII_LAST = 126 };

typedef struct {
    uint32_t guest, bytes, offset;
} RaceSceneHudSpan;

typedef struct {
    uint32_t guest, size, value;
    uint8_t *live;
} RaceSceneHudOutput;

typedef struct {
    uint32_t state, indices, destination;
    float remaining;
    unsigned index_count, destination_count;
    uint8_t *live_remaining, *live_indices, *live_destination;
    uint8_t next_indices[SCENE_HUD_SCROLL_LIMIT];
    uint16_t next_destination[SCENE_HUD_SCROLL_LIMIT];
} RaceSceneHudScroll;

typedef struct {
    uint32_t material;
    int32_t x_offset, y_offset, width, height, u, v, spacing;
} RaceSceneHudMapGlyph;

typedef struct {
    RaceSceneHudMapGlyph dot, cross;
    uint32_t font;
    float near_plane, opacity;
    unsigned dots;
    bool available;
} RaceSceneHudMapSource;

typedef struct {
    int8_t page, spacing;
    int16_t advance, y_offset, x_offset, u, v, width, height;
} RaceSceneHudFontGlyph;

typedef struct {
    uint32_t guest, materials[SCENE_HUD_FONT_PAGES];
    unsigned first, last;
    int16_t line_height;
    bool uppercase_only;
    RaceSceneHudFontGlyph glyphs[SCENE_HUD_ASCII_LAST - SCENE_HUD_ASCII_FIRST + 1];
} RaceSceneHudFont;

typedef struct {
    float near_plane;
    unsigned font_count, entries[2];
    uint8_t palette[10][3];
    RaceSceneHudFont fonts[SCENE_HUD_FONTS];
} RaceSceneHudTextSource;

typedef enum {
    HUD_TEXT_REJECT_PAGE, HUD_TEXT_REJECT_FONT, HUD_TEXT_REJECT_MATERIAL, HUD_TEXT_REJECT_ADDRESS,
    HUD_TEXT_REJECT_STRING, HUD_TEXT_REJECT_BINDING, HUD_TEXT_REJECT_ALTERNATE, HUD_TEXT_REJECT_LINES,
    HUD_TEXT_REJECT_CLIP, HUD_TEXT_REJECT_COLOR, HUD_TEXT_REJECT_STYLE, HUD_TEXT_REJECT_CHAR,
    HUD_TEXT_REJECT_METRICS, HUD_TEXT_REJECT_GEOMETRY, HUD_TEXT_REJECT_LIST, HUD_TEXT_REJECT_COUNT,
} RaceSceneHudTextReject;

typedef struct {
    _Alignas(8) uint8_t bytes[SCENE_HUD_BYTES + SCENE_HUD_PAGES * 4096];  // packed ranges, then whole pages
    bool page_copied[SCENE_HUD_PAGES];
    RaceSceneHudSpan spans[SCENE_HUD_SPANS];
    uint64_t span_pages[SCENE_HUD_SPAN_PAGES];
    RaceSceneHudOutput outputs[SCENE_HUD_OUTPUTS];
    RaceSceneHudScroll scroll;
    RaceSceneHudMapSource map;
    RaceSceneHudTextSource text;
    unsigned text_rejected[HUD_TEXT_REJECT_COUNT];
    uint32_t text_rejected_detail[HUD_TEXT_REJECT_COUNT];
    unsigned used, count, output_count, rejected_at;
} RaceSceneHud;

bool race_scene_hud_capture(RaceSceneHud *hud, RaceSceneResolve *resolve);
void race_scene_hud_capture_native(RaceSceneHud *hud, RaceSceneResolve *resolve, bool map, bool text);
bool race_scene_view_capture_renderer(RaceSceneHud *hud, RaceSceneResolve *resolve, uint32_t viewport);
bool race_scene_view_capture_geometry(RaceSceneHud *hud, RaceSceneResolve *resolve, uint32_t guest, size_t bytes);
void *race_scene_hud_at(RaceSceneHud *hud, uint32_t guest, size_t size, RaceSceneScalarBinding *binding);
void race_scene_hud_publish(const RaceSceneHud *hud);
// Index of a guest page (address >> 12) among the private whole pages, -1 for others.
int race_scene_hud_page_slot(uint32_t page);
bool race_scene_hud_validated(RaceSceneHud *hud);

typedef struct {
    uint32_t eax;
    unsigned quads;
} RaceSceneHudMapResult;

// Replaces the map-only 44ff30 call used by 450280. On success the caller
// sets EAX and performs the cdecl RET. The rest of the nonvolatile guest
// registers and x87 stack are unchanged. The resolver must return only
// writable private scene memory and leave a missing binding untouched.
// Failure performs no guest writes.
bool race_scene_hud_native_map(RaceSceneHud *hud, RaceSceneResolve *write, RaceSceneHudMapResult *result);

typedef struct {
    uint32_t eax;
    unsigned quads;
} RaceSceneHudTextResult;

// Replaces one 42e150 string/page call made by 42ec50. The caller retains
// font selection and dirty-rectangle handling. The same private-only
// resolver and cdecl return contract as race_scene_hud_native_map apply.
bool race_scene_hud_native_text(RaceSceneHud *hud, RaceSceneResolve *write, uint32_t text, uint32_t font,
    int16_t page, RaceSceneHudTextResult *result);
const char *race_scene_hud_text_reject_name(RaceSceneHudTextReject reason);

#endif
