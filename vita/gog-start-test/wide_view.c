#include "wide_view.h"
#include "race_tick.h"
#include "face_pack_live.h"
#include "vita_graphics.h"

#include <math.h>
#include <psp2/io/fcntl.h>
#include <stdbool.h>
#include <string.h>

// Guest layout (GOG EXE, see build/rea/SW_RACER_RE): swrViewport keeps its logical
// rectangle at 0x20 and its clip matrix at 0xf0; swrViewport_Setup multiplies the
// view with that clip matrix into the scene's model-view-projection at 0x00e37580
// (row vectors, rows vA..vD), from which every node's culling frustum is derived.
// The current rdCamera keeps its canvas at 0x04, focal length at 0x3c, aspect at
// 0x40 and its polygon clipping frustum at 0x48 (rdCamera_BuildFOV).
enum {
    CAMERA_REF = 0x00df7f2c, MODEL_MVP = 0x00e37580,
    VIEWPORT_RECT = 0x20, VIEWPORT_CLIP = 0xf0,
    CAMERA_CANVAS = 0x04, CAMERA_FOCAL = 0x3c, CAMERA_ASPECT = 0x40, CAMERA_FRUSTUM = 0x48,
    CANVAS_RECT = 0x10,
    FRUSTUM_X_BOUNDS = 36, FRUSTUM_MIN_X = 48, FRUSTUM_SIDE_NORMALS = 52,
};

static FILE *report;
static float written_mvp[4];
static unsigned widened, skipped_viewport, skipped_camera;

void wide_view_install(FILE *log)
{
    report = log;
    const bool wide = sceIoRemove("ux0:/data/SW_RACER/screen-4x3.txt") < 0;
    // Option (marker screen-render, content = width): a smaller render size, scaled
    // up to the full screen. GXM keeps depth in 32-pixel tiles, and the depth readback
    // needs the surface to match them, so both sides are multiples of 32 with the
    // height nearest to the 960:544 ratio (736 → 736 × 416).
    unsigned width = VITA_WIDE_TARGET_WIDTH, height = VITA_WIDE_TARGET_HEIGHT;
    FILE *marker = fopen("ux0:/data/SW_RACER/screen-render.txt", "rb");
    if (marker) {
        unsigned requested = 0;
        const bool parsed = fscanf(marker, "%u", &requested) == 1;
        fclose(marker);
        sceIoRemove("ux0:/data/SW_RACER/screen-render.txt");
        if (parsed && requested >= 480 && requested <= VITA_WIDE_TARGET_WIDTH && requested % 32 == 0) {
            width = requested;
            height = (requested * VITA_WIDE_TARGET_HEIGHT + VITA_WIDE_TARGET_WIDTH * 16) / (VITA_WIDE_TARGET_WIDTH * 32) * 32;
        } else {
            fprintf(log, "screen_render_error=invalid width=%u\n", requested);
        }
    }
    vita_graphics_set_widescreen(wide, width, height);
    if (wide) {
        fprintf(log, "screen_format=wide target=%ux%u game_offset=%.2f\n", width, height, (double)VITA_WIDE_OFFSET);
    } else {
        fputs("screen_format=4x3\n", log);
    }
}

static bool widen_culling(uc_engine *uc, uint32_t viewport, float tangent, float *scale_out)
{
    // The clip matrix keeps 1/tan(half the horizontal view) in vA.x; only the x
    // column of the view-projection depends on it. Lowering it to the widened
    // tangent of the camera widens culling without touching depth or the vertical
    // view. A view that is already wide enough stays as it is, so repeated calls
    // per setup are harmless.
    float mvp[16], clip;
    if (uc_mem_read(uc, MODEL_MVP, mvp, sizeof(mvp)) != UC_ERR_OK
        || uc_mem_read(uc, viewport + VIEWPORT_CLIP, &clip, sizeof(clip)) != UC_ERR_OK
        || !isfinite(clip) || clip <= 0.0f) return false;
    const float wanted = 1.0f / tangent;
    *scale_out = 1.0f;
    if (wanted >= clip) return true;
    const float scale = wanted / clip;
    *scale_out = scale;
    const float current[4] = {mvp[0], mvp[4], mvp[8], mvp[12]};
    if (memcmp(current, written_mvp, sizeof(current))) {
        for (unsigned row = 0; row < 4; ++row) written_mvp[row] = mvp[row * 4] *= scale;
        if (uc_mem_write(uc, MODEL_MVP, mvp, sizeof(mvp)) != UC_ERR_OK) return false;
    }
    return uc_mem_write(uc, viewport + VIEWPORT_CLIP, &wanted, sizeof(wanted)) == UC_ERR_OK;
}

static bool widen_clipping(uc_engine *uc, float extra, float *focal_out, float *half_out)
{
    // Rebuild the horizontal planes of rdCamera_BuildFOV for a canvas that is
    // `extra` game pixels wider on each side. The focal length (and with it the
    // projection) stays the game's own, so the picture is not zoomed.
    uint32_t camera, canvas, frustum;
    float focal, aspect;
    int32_t rect[4];
    if (uc_mem_read(uc, CAMERA_REF, &camera, sizeof(camera)) != UC_ERR_OK || !camera
        || uc_mem_read(uc, camera + CAMERA_CANVAS, &canvas, sizeof(canvas)) != UC_ERR_OK || !canvas
        || uc_mem_read(uc, camera + CAMERA_FOCAL, &focal, sizeof(focal)) != UC_ERR_OK
        || uc_mem_read(uc, camera + CAMERA_ASPECT, &aspect, sizeof(aspect)) != UC_ERR_OK
        || uc_mem_read(uc, camera + CAMERA_FRUSTUM, &frustum, sizeof(frustum)) != UC_ERR_OK || !frustum
        || uc_mem_read(uc, canvas + CANVAS_RECT, rect, sizeof(rect)) != UC_ERR_OK
        || !isfinite(focal) || focal <= 0.0f || aspect != 1.0f
        || rect[0] != 0 || rect[1] != 0 || rect[2] < 639 || rect[2] > 640 || rect[3] < 479 || rect[3] > 480) {
        if (skipped_camera++ < 4 && report) {
            fprintf(report, "wide_view_skip reason=camera camera=%08x canvas=%08x focal=%.3f aspect=%.3f"
                " rect=%d,%d,%d,%d\n", camera, canvas, (double)focal, (double)aspect, rect[0], rect[1], rect[2], rect[3]);
        }
        return false;
    }
    const float half = (rect[2] - rect[0]) * 0.5f + extra;
    const float bounds[2] = {-half / focal, half / focal}, min_x = -(half + 1.0f) / focal;
    const float length = sqrtf(focal * focal + half * half);
    const float normals[6] = {-focal / length, -half / length, 0.0f, focal / length, -half / length, 0.0f};
    *focal_out = focal;
    *half_out = half;
    return uc_mem_write(uc, frustum + FRUSTUM_X_BOUNDS, bounds, sizeof(bounds)) == UC_ERR_OK
        && uc_mem_write(uc, frustum + FRUSTUM_MIN_X, &min_x, sizeof(min_x)) == UC_ERR_OK
        && uc_mem_write(uc, frustum + FRUSTUM_SIDE_NORMALS, normals, sizeof(normals)) == UC_ERR_OK;
}

void wide_view_scene(uc_engine *uc, uint32_t viewport)
{
    const float margin = vita_graphics_wide_margin();
    if (margin <= 0.0f || !viewport) return;
    // Two extra game pixels per side keep geometry at the outer edge.
    const float extra = margin + 2.0f;
    float focal = 0.0f, half = 0.0f, scale = 1.0f;
    if (!widen_clipping(uc, extra, &focal, &half)) return;
    const bool culled = widen_culling(uc, viewport, half / focal, &scale);
    if (!culled && skipped_viewport++ < 4 && report)
        fprintf(report, "wide_view_skip reason=viewport viewport=%08x\n", viewport);
    if (culled && widened++ == 0 && report) {
        int32_t rect[4] = {0, 0, 0, 0};
        uc_mem_read(uc, viewport + VIEWPORT_RECT, rect, sizeof(rect));
        fprintf(report, "wide_view=active viewport=%08x rect=%d,%d,%d,%d cull_scale=%.5f focal=%.3f clip_half=%.2f\n",
            viewport, rect[0], rect[1], rect[2], rect[3], (double)scale, (double)focal, (double)half);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Punkt 12 (10.40): das Renn-HUD auf die volle Breite verteilen.
//
// Das Spiel legt die Lage jedes HUD-Elements in seinen eigenen Daten fest, im Entwurfsraum 320 × 240 (ein Punkt = zwei
// Spielpixel): Sprite-Tabelle (x, y, Breitenfaktor je Sprite), Textliste des Bildes (x, y je Zeichenkette) und Punkte der
// Minikarte. Der Tick füllt sie, die Bildfunktion (HUD_FRAME) zeichnet sie. Jedes Element rückt als Ganzes um den Platz
// nach außen, der auf seiner Seite hinzugekommen ist (52 Entwurfspunkte = 104 Spielpixel); mittige bleiben.
//
// Texte und Minikarte: unmittelbar vor der Bildfunktion in den Daten verschoben und nach ihrem Rücksprung (HUD_FRAME_RETURN)
// zurückgesetzt, beides als Unicorn-Haken auf dem Spielthread. Dort kommt jedes Bild an, bevor der Port entscheidet, wer es
// baut; das Abbild von Kern 2 übernimmt die Werte bei der Übergabe (uc_mem_write meldet die Seiten über die Hülle in
// race_view_serial.c). Alle Zeichenwege (x86, Übersetzung, nativer Text, native Minikarte) lesen dieselben Daten.
//
// Sprites: swrSprite_Draw schneidet jedes Sprite am Sprite-Ausschnitt, den swrSprite_InitDrawing vor jedem Durchgang auf
// 0…639 × 0…479 Spielpixel setzt. In den Daten verschoben käme ein Sprite im Seitenstreifen nicht an. Deshalb verschiebt
// der Port die fertigen Flächen der Sprites im Flächen-Cache, nach dem Schnitt und vor dem Zeichnen, je Sprite erkannt an
// Material und Lage. Das geschieht dort, wo die Bildfunktion lief: auf dem Spielthread (dieselben Haken) oder auf Kern 2
// (race_tick.c, run_scene_dispatch_image und run_scene_dispatch_hud). Der Speicher kommt dabei über race_tick_mapped_*.
enum {
    HUD_FRAME = 0x00483cb0, HUD_FRAME_RETURN = 0x00445a1f,
    HUD_SPRITE_COUNT = 0x004b91b8, HUD_SPRITES = 0x00e9ba60, HUD_SPRITE_BYTES = 32, HUD_SPRITE_RANGE = 63,
    SPRITE_X = 0, SPRITE_Y = 2, SPRITE_SCALE_X = 8, SPRITE_SCALE_Y = 0xc, SPRITE_FLAGS = 0x14, SPRITE_TEXTURE = 0x1c,
    SPRITE_VISIBLE = 0x20, SPRITE_CENTERED = 0x1000, SPRITE_BAND = 13,
    TEXTURE_WIDTH = 0, TEXTURE_HEIGHT = 2, TEXTURE_PAGES = 0xc, TEXTURE_PAGE_TABLE = 0x10, PAGE_BYTES = 8, PAGE_MATERIAL = 4,
    HUD_TEXT_COUNT = 0x0050c750, HUD_TEXT_XY = 0x00e34860, HUD_TEXT_STRINGS = 0x00e2c380,
    HUD_TEXT_CLIPPED = 0x00e2be80, HUD_TEXT_BYTES = 128, HUD_TEXT_LIMIT = 128,
    HUD_DOT_COUNT = 0x0050c764, HUD_DOT_XY = 0x00e2c080, HUD_DOT_LIMIT = 190,
    HUD_FONT_LIST = 0x00e99720, HUD_FONT_COUNT = 0x0050c0c0, HUD_FONTS = 7,
    HUD_LOCAL_PLAYERS = 0x0050ca18, HUD_EVENT_MANAGERS = 0x004bfec0, HUD_JUDGE_TAG = 0x4a646765,
    JUDGE_FLAGS = 8, JUDGE_HUD_MODE = 0x124, JUDGE_LAST_HUD_STATE = 2, JUDGE_TEARDOWN_STATE = 6, JUDGE_TIMER = 0x0c, HUD_MODE_GAP_ARROWS = 0,
    HUD_OPAQUE_FACES = 0x005330c0, HUD_OPAQUE_COUNT = 0x006930c8, HUD_ALPHA_FACES = 0x006830c8, HUD_ALPHA_COUNT = 0x00af30d8,
    HUD_FLUSHED_COUNT = 0x00deb0e8,  // Flächen, die beide Listen seit Bildbeginn ausgegeben haben
    HUD_FACE_BYTES = 64, HUD_FACE_LIMIT = 1024, FACE_CORNERS = 8, FACE_XYZ = 0x10, FACE_MATERIAL = 0x1c, FACE_CORNER_LIMIT = 16,
    HUD_PLAN_LIMIT = 96, HUD_PAGE_LIMIT = 16,
    DESIGN_WIDTH = 320, TOP_BAR_LIMIT = 50, TOP_BAND_LIMIT = 60,
    // 10.53, obere Leiste am Rand (Standard seit 10.55, Marker hud-top-off): Zahlen, Rahmen und Kappen bleiben so viele Entwurfspunkte unter dem Rand (≈ 6,8 Bildpixel; in
    // 10.40 saßen die Zahlen am Rand), das Band reicht vom Rand bis unter sie und wird dafür in der Höhe gestreckt (Nutzer, 15. Dezember).
    TOP_EDGE_MARGIN = 3,
};

// Regel je Sprite-Nummer des Renn-HUD (swrPlayerHUD_LoadRaceHUD, Lage aus den Aufrufen von swrSprite_SetPos in der EXE,
// tools/auswertung/hud-positionen.py). Nummern ab 63 (Sonne, Linsenreflexe, Wetter, Weltsprites, Ampel, Medaillen) bleiben.
typedef enum {
    HUD_KEEP, HUD_LEFT, HUD_RIGHT, HUD_STRETCH_LEFT, HUD_STRETCH_RIGHT, HUD_STRETCH_BOTH, HUD_BY_POSITION, HUD_GAP_MARKER,
} HudRule;

static const uint8_t hud_sprite_rules[HUD_SPRITE_RANGE] = {
    // Obere Leiste: 0 linke Kappe, 11 Verbinder bis zur Mitte, 4 Mittelstück, 12 Verbinder, 1 rechte Kappe, 13 Band über die
    // ganze Breite. Die Verbinder und das Band werden gedehnt, damit die Leiste zusammenhängt.
    [0] = HUD_LEFT, [1] = HUD_RIGHT, [4] = HUD_KEEP, [11] = HUD_STRETCH_LEFT, [12] = HUD_STRETCH_RIGHT,
    [13] = HUD_STRETCH_BOTH,
    // Tacho und Schubanzeige unten rechts (swrObjJdge_LayoutHudFrameSprites, swrObjJdge_DrawSpeedDialHud), 19–22 zweiter Spieler.
    [2] = HUD_RIGHT, [3] = HUD_RIGHT, [10] = HUD_RIGHT, [14] = HUD_RIGHT, [15] = HUD_RIGHT, [16] = HUD_RIGHT,
    [17] = HUD_RIGHT, [18] = HUD_RIGHT, [19] = HUD_RIGHT, [20] = HUD_RIGHT, [21] = HUD_RIGHT, [22] = HUD_RIGHT,
    // 5, 6, 23: Linien ohne Textur, das Spiel zeichnet sie nicht. 7, 8, 9: Rahmen der seltenen HUD-Arten Ring und Abstandspfeile,
    // 24: Lage unbekannt. Diese vier nach der Lage ihrer Mitte.
    [7] = HUD_BY_POSITION, [8] = HUD_BY_POSITION, [9] = HUD_BY_POSITION, [24] = HUD_BY_POSITION,
    [25] = HUD_RIGHT,  // Hintergrund der Minikarte
    [26] = HUD_KEEP,   // Balken des Pausenmenüs, mittig
    // Triebwerksanzeige links (swrRace_InRaceEngineUI), 35–42 zweiter Spieler.
    [27] = HUD_LEFT, [28] = HUD_LEFT, [29] = HUD_LEFT, [30] = HUD_LEFT, [31] = HUD_LEFT, [32] = HUD_LEFT, [33] = HUD_LEFT,
    [34] = HUD_LEFT, [35] = HUD_LEFT, [36] = HUD_LEFT, [37] = HUD_LEFT, [38] = HUD_LEFT, [39] = HUD_LEFT, [40] = HUD_LEFT,
    [41] = HUD_LEFT, [42] = HUD_LEFT,
    // 43–62: je Fahrer ein Zeichen. Nur bei den Abstandspfeilen am rechten Rand gehört es zum HUD, sonst steht es über dem Pod
    // in der Welt (swrPlayerHUD_RenderWorldSprites) oder läuft auf dem Ring.
    [43] = HUD_GAP_MARKER, [44] = HUD_GAP_MARKER, [45] = HUD_GAP_MARKER, [46] = HUD_GAP_MARKER, [47] = HUD_GAP_MARKER,
    [48] = HUD_GAP_MARKER, [49] = HUD_GAP_MARKER, [50] = HUD_GAP_MARKER, [51] = HUD_GAP_MARKER, [52] = HUD_GAP_MARKER,
    [53] = HUD_GAP_MARKER, [54] = HUD_GAP_MARKER, [55] = HUD_GAP_MARKER, [56] = HUD_GAP_MARKER, [57] = HUD_GAP_MARKER,
    [58] = HUD_GAP_MARKER, [59] = HUD_GAP_MARKER, [60] = HUD_GAP_MARKER, [61] = HUD_GAP_MARKER, [62] = HUD_GAP_MARKER,
};

// Teile der oberen Leiste für die Leiste am oberen Rand (top_edge).
static bool hud_top_bar_sprite(unsigned id)
{
    return id == 0 || id == 1 || id == 4 || id == 11 || id == 12 || id == SPRITE_BAND;
}

typedef struct {
    uint32_t guest;
    uint8_t first, last;
    bool uppercase_only, valid;
    int16_t advance[256];
} HudFont;

// Ein Sprite (eine Texturseite) für die Flächen: ursprüngliches Rechteck in Spielpixeln und Ziel x' = left_to + (x − left) · k.
typedef struct {
    uint32_t material;
    float left, right, top, bottom, left_to, factor, top_to, factor_y;
} HudSpritePage;

// Eine Flächenliste des Spiels in diesem Bild: bis wohin ihre Flächen schon behandelt sind.
typedef struct {
    unsigned done;
    uint32_t drawn_at;  // Stand von HUD_FLUSHED_COUNT bei ihrer letzten Ausgabe, danach ist sie leer
    bool drawn;
} HudFaceList;

typedef enum { HUD_LIST_OPAQUE, HUD_LIST_ALPHA, HUD_LISTS } HudListId;

static const struct {
    uint32_t faces, count;
} hud_lists[HUD_LISTS] = {{HUD_OPAQUE_FACES, HUD_OPAQUE_COUNT}, {HUD_ALPHA_FACES, HUD_ALPHA_COUNT}};

typedef struct {
    bool active;
    unsigned pages;
    HudFaceList list[HUD_LISTS];
    HudSpritePage page[HUD_PLAN_LIMIT];
    unsigned planned, faces, early_faces;  // Zähler für das Protokoll (nur gelesen vom Spielthread)
} HudFaces;

static struct {
    uc_engine *uc;
    int shift;            // Entwurfspunkte je Seite (51,76 gerundet)
    bool distribute, top_edge;
    // Texte und Minikarte: Wörter vorher und nachher für das Zurücksetzen.
    bool applied;
    unsigned text_words, dot_words;
    uint32_t text_before[HUD_TEXT_LIMIT], text_after[HUD_TEXT_LIMIT];
    uint32_t dot_before[HUD_DOT_LIMIT], dot_after[HUD_DOT_LIMIT];
    char strings[HUD_TEXT_LIMIT][HUD_TEXT_BYTES];
    HudFont fonts[HUD_FONTS];
    uint32_t font_guests[HUD_FONTS], font_count;
    uint32_t judge_manager;
    // 17. Dezember (Nutzer, Slim 10.76, Executioner): Abbau direkt aus dem Rennen („Quit Race“), siehe hud_race.
    bool teardown_from_race;
    // Protokoll: je Rennen und Richterzustand eine Zeile mit den Elementen.
    bool racing;
    int logged_state;
    unsigned frames, restored_late, texts[3], dots, races;
} hud;

static HudFaces hud_faces[WIDE_HUD_CONTEXTS];

static bool hud_read(uint32_t address, void *bytes, size_t size)
{
    return !size || uc_mem_read(hud.uc, address, bytes, size) == UC_ERR_OK;
}

static bool hud_read32(uint32_t address, uint32_t *value)
{
    return hud_read(address, value, sizeof(*value));
}

// Lesen über die Speicherwahl des Ports: Spielthread live, Kern 2 sein Abbild.
static bool mapped32(uint32_t address, uint32_t *value)
{
    const void *data = race_tick_mapped_read(address, sizeof(*value));
    if (!data) return false;
    memcpy(value, data, sizeof(*value));
    return true;
}

// Kennung, Zahl und erstes Objekt eines Ereignis-Verwalters. Wort für Wort: Liegt der Verwalter über der Grenze zweier Heapstücke, gibt es
// keine Adresse für alle fünf Wörter am Stück (wie bei der Texturliste, 12.01).
static bool event_manager(uint32_t list, unsigned index, uint32_t *tag, uint32_t *count, uint32_t *object)
{
    uint32_t manager;
    return mapped32(list + index * 4, &manager) && manager && mapped32(manager, tag) && mapped32(manager + 8, count)
        && mapped32(manager + 16, object);
}

// Der Richter ('Jdge') steht in der Liste der Ereignis-Verwalter wie in race_drive.c postrace_judge. Rennen mit HUD:
// Countdown (Zustand 0), Fahrt (1), Zieleinlauf (2), ein Spieler. Kamerafahrt, Ergebnis und Menüs (3–6) bleiben.
// Ausnahme Abbau (6): swrObjJdge_Clear (0x45d0b0) setzt ihn bei „Quit Race“/„Restart Race“ und am Ende der Zielfahrt
// direkt aus 0–2 und zählt den Timer (+0x0c) von 0,5 s herunter, während das Rennbild mit HUD weiterläuft; ohne Ausnahme
// sprang das HUD dort auf 4:3. Danach bleibt der Richter in Ergebnis und Menüs auf 6 (Timer abgelaufen, 1061 folge):
// darum nur bei laufendem Timer und wenn der Abbau unmittelbar auf 0–2 folgt (hud.teardown_from_race, hud_frame_enter).
static bool hud_race(uint32_t *state, uint32_t *hud_mode)
{
    uint32_t list, players, judge = 0;
    if (!mapped32(HUD_EVENT_MANAGERS, &list) || !list) return false;
    for (unsigned i = 0; i < 16 && !judge; ++i) {
        uint32_t tag, count, object;
        if (!event_manager(list, i, &tag, &count, &object)) return false;
        if (tag == HUD_JUDGE_TAG) {
            if (!count) return false;
            judge = object;
        }
    }
    if (!judge || !mapped32(judge + JUDGE_FLAGS, state)) return false;
    *state &= 0xf;
    uint32_t timer_bits = 0;
    float timer = 0.0f;
    if (*state == JUDGE_TEARDOWN_STATE && mapped32(judge + JUDGE_TIMER, &timer_bits)) memcpy(&timer, &timer_bits, sizeof(timer));
    const bool racing = *state <= JUDGE_LAST_HUD_STATE
        || (*state == JUDGE_TEARDOWN_STATE && hud.teardown_from_race && timer > 0.0f && timer <= 0.5f);
    return racing && mapped32(judge + JUDGE_HUD_MODE, hud_mode) && mapped32(HUD_LOCAL_PLAYERS, &players) && players == 1;
}

// Spielthread, einmal je Bild vor hud_race: merkt sich, ob der Abbau direkt aus dem Rennen kam.
static void hud_track_teardown(void)
{
    uint32_t list, judge = 0, state;
    if (!mapped32(HUD_EVENT_MANAGERS, &list) || !list) return;
    for (unsigned i = 0; i < 16 && !judge; ++i) {
        uint32_t tag, count, object;
        if (!event_manager(list, i, &tag, &count, &object)) return;
        if (tag == HUD_JUDGE_TAG) judge = count ? object : 0;
    }
    if (!judge || !mapped32(judge + JUDGE_FLAGS, &state)) {
        hud.teardown_from_race = false;
        return;
    }
    state &= 0xf;
    if (state <= JUDGE_LAST_HUD_STATE) hud.teardown_from_race = true;
    else if (state != JUDGE_TEARDOWN_STATE) hud.teardown_from_race = false;
}

// Linkes Drittel −1, Mitte 0, rechtes Drittel +1.
static int hud_side(float center)
{
    return center * 3 < DESIGN_WIDTH ? -1 : center * 3 > 2 * DESIGN_WIDTH ? 1 : 0;
}

static int16_t get16(const uint8_t *record, unsigned offset)
{
    int16_t value;
    memcpy(&value, record + offset, sizeof(value));
    return value;
}

// ---- Sprites: Plan vor der Bildfunktion, Flächen danach ----

void wide_view_hud_faces_begin(WideHudContext context)
{
    HudFaces *faces = &hud_faces[context];
    faces->active = false;
    faces->pages = 0;
    uint32_t state, hud_mode, count, opaque, alpha;
    if ((!hud.distribute && !hud.top_edge) || !hud_race(&state, &hud_mode) || !mapped32(HUD_SPRITE_COUNT, &count) || !count
        || !mapped32(HUD_OPAQUE_COUNT, &opaque) || !mapped32(HUD_ALPHA_COUNT, &alpha)) return;
    const unsigned sprites = count < HUD_SPRITE_RANGE ? count : HUD_SPRITE_RANGE;
    const uint8_t *records = race_tick_mapped_read(HUD_SPRITES, sprites * HUD_SPRITE_BYTES);
    if (!records) return;
    const float shift = hud.distribute ? 2.0f * hud.shift : 0.0f;
    // Variante obere Leiste am Rand: Zahlen, Rahmen und Kappen um die Höhe des Bandes weniger TOP_EDGE_MARGIN nach oben, das Band
    // selbst mit seiner Oberkante an den Rand und mit seiner Unterkante dorthin, wo sie mit den Zahlen hinkommt (gestreckt).
    float dy = 0.0f, band_dy = 0.0f;
    if (hud.top_edge && sprites > SPRITE_BAND) {
        const uint8_t *band = records + SPRITE_BAND * HUD_SPRITE_BYTES;
        uint32_t flags, texture;
        memcpy(&flags, band + SPRITE_FLAGS, sizeof(flags));
        memcpy(&texture, band + SPRITE_TEXTURE, sizeof(texture));
        const int top = get16(band, SPRITE_Y);
        if ((flags & SPRITE_VISIBLE) && texture && top > TOP_EDGE_MARGIN && top < TOP_BAND_LIMIT) {
            dy = -2.0f * (top - TOP_EDGE_MARGIN);
            band_dy = -2.0f * top;
        }
    }
    for (unsigned id = 0; id < sprites; ++id) {
        const uint8_t *record = records + id * HUD_SPRITE_BYTES;
        const HudRule rule = (HudRule)hud_sprite_rules[id];
        const float lift = hud_top_bar_sprite(id) ? dy : 0.0f;
        uint32_t flags, texture;
        float scale_x, scale_y;
        memcpy(&flags, record + SPRITE_FLAGS, sizeof(flags));
        memcpy(&texture, record + SPRITE_TEXTURE, sizeof(texture));
        memcpy(&scale_x, record + SPRITE_SCALE_X, sizeof(scale_x));
        memcpy(&scale_y, record + SPRITE_SCALE_Y, sizeof(scale_y));
        if (!(flags & SPRITE_VISIBLE) || !texture || (rule == HUD_KEEP && !lift)
            || (rule == HUD_GAP_MARKER && hud_mode != HUD_MODE_GAP_ARROWS) || !isfinite(scale_x) || !isfinite(scale_y)) continue;
        const uint8_t *header = race_tick_mapped_read(texture, 0x14);
        if (!header) continue;
        uint16_t texture_width, texture_height, page_count;
        uint32_t page_table;
        memcpy(&texture_width, header + TEXTURE_WIDTH, sizeof(texture_width));
        memcpy(&texture_height, header + TEXTURE_HEIGHT, sizeof(texture_height));
        memcpy(&page_count, header + TEXTURE_PAGES, sizeof(page_count));
        memcpy(&page_table, header + TEXTURE_PAGE_TABLE, sizeof(page_table));
        const uint8_t *table = page_count && page_count <= HUD_PAGE_LIMIT && page_table
            ? race_tick_mapped_read(page_table, page_count * PAGE_BYTES) : NULL;
        if (!table || !texture_width || !texture_height) continue;
        // Rechteck wie swrSprite_Draw2/Draw1: Lage × 2, Größe = Textur × Faktor × 2, mit Flag 0x1000 um die Mitte.
        const float width = texture_width * scale_x * 2.0f, height = texture_height * scale_y * 2.0f;
        float left = get16(record, SPRITE_X) * 2.0f, top = get16(record, SPRITE_Y) * 2.0f;
        if (flags & SPRITE_CENTERED) {
            left -= width * 0.5f;
            top -= height * 0.5f;
        }
        if (!(width > 0.0f) || !(height > 0.0f)) continue;
        float left_to = left, width_to = width;
        switch (rule) {
        case HUD_LEFT: left_to = left - shift; break;
        case HUD_RIGHT: left_to = left + shift; break;
        case HUD_GAP_MARKER: left_to = left + shift; break;
        case HUD_STRETCH_LEFT: left_to = left - shift; width_to = width + shift; break;
        case HUD_STRETCH_RIGHT: width_to = width + shift; break;
        case HUD_STRETCH_BOTH: left_to = left - shift; width_to = width + 2.0f * shift; break;
        case HUD_BY_POSITION: left_to = left + hud_side((left + width * 0.5f) * 0.5f) * shift; break;
        case HUD_KEEP: break;
        }
        if (left_to == left && width_to == width && !lift) continue;
        for (unsigned page = 0; page < page_count && faces->pages < HUD_PLAN_LIMIT; ++page) {
            uint32_t material;
            memcpy(&material, table + page * PAGE_BYTES + PAGE_MATERIAL, sizeof(material));
            if (!material) continue;
            // Band: Oberkante um band_dy (an den Rand), Unterkante um lift (unter die Zahlen); sonst beide um lift.
            const float top_to = id == SPRITE_BAND && lift ? top + band_dy : top + lift;
            const float bottom_to = top + height + lift;
            faces->page[faces->pages++] = (HudSpritePage){.material = material, .left = left, .right = left + width,
                .top = top, .bottom = top + height, .left_to = left_to, .factor = width_to / width, .top_to = top_to,
                .factor_y = (bottom_to - top_to) / height};
        }
    }
    faces->list[HUD_LIST_OPAQUE] = (HudFaceList){.done = opaque};
    faces->list[HUD_LIST_ALPHA] = (HudFaceList){.done = alpha};
    faces->active = faces->pages != 0;
    faces->planned += faces->active;
}

static unsigned hud_move_faces(const HudFaces *faces, uint32_t base, unsigned count, unsigned begin, bool game_thread)
{
    const uint8_t *records = count > begin ? race_tick_mapped_read(base + begin * HUD_FACE_BYTES, (count - begin) * HUD_FACE_BYTES) : NULL;
    if (!records) return 0;
    unsigned moved = 0;
    for (unsigned index = 0; index < count - begin; ++index) {
        const uint8_t *face = records + index * HUD_FACE_BYTES;
        uint32_t material, corners, xyz;
        memcpy(&material, face + FACE_MATERIAL, sizeof(material));
        unsigned candidate = 0;
        while (candidate < faces->pages && faces->page[candidate].material != material) ++candidate;
        if (candidate == faces->pages) continue;
        memcpy(&corners, face + FACE_CORNERS, sizeof(corners));
        memcpy(&xyz, face + FACE_XYZ, sizeof(xyz));
        if (!corners || corners > FACE_CORNER_LIMIT || !xyz) continue;
        const float *point = race_tick_mapped_read(xyz, corners * 3 * sizeof(float));
        if (!point) continue;
        float center_x = 0.0f, center_y = 0.0f;
        for (unsigned corner = 0; corner < corners; ++corner) {
            center_x += point[corner * 3];
            center_y += point[corner * 3 + 1];
        }
        center_x /= corners;
        center_y /= corners;
        // Gleiche Textur bei mehreren Sprites (Kappen, Verbinder, Tacho): das Sprite, in dessen Rechteck die Mitte liegt.
        const HudSpritePage *page = NULL;
        for (unsigned i = candidate; i < faces->pages && !page; ++i) {
            const HudSpritePage *plan = &faces->page[i];
            if (plan->material == material && center_x >= plan->left - 2.0f && center_x <= plan->right + 2.0f
                && center_y >= plan->top - 2.0f && center_y <= plan->bottom + 2.0f) page = plan;
        }
        float *target = page ? race_tick_mapped_write(xyz, corners * 3 * sizeof(float)) : NULL;
        if (!target) continue;
        for (unsigned corner = 0; corner < corners; ++corner) {
            target[corner * 3] = page->left_to + (target[corner * 3] - page->left) * page->factor;
            target[corner * 3 + 1] = page->top_to + (target[corner * 3 + 1] - page->top) * page->factor_y;
        }
        // 11.09 (Punkt 60): its vertices packed in advance by the HUD sprite cache are the unmoved ones.
        if (game_thread) face_pack_hud_packet_forget(xyz);
        ++moved;
    }
    return moved;
}

// Verschiebt, was seit dem letzten Aufruf in die Liste kam. drawing: das Spiel gibt sie gerade aus und leert sie danach.
static unsigned hud_move_new(HudFaces *faces, HudListId id, bool drawing, bool game_thread)
{
    HudFaceList *list = &faces->list[id];
    uint32_t count, flushed = 0;
    if (!mapped32(hud_lists[id].count, &count) || count > HUD_FACE_LIMIT) return 0;
    mapped32(HUD_FLUSHED_COUNT, &flushed);
    if ((list->drawn && flushed != list->drawn_at) || count < list->done) *list = (HudFaceList){0};
    const unsigned moved = hud_move_faces(faces, hud_lists[id].faces, count, list->done, game_thread);
    list->done = count;
    if (drawing) {
        list->drawn = true;
        list->drawn_at = flushed;
    }
    return moved;
}

void wide_view_hud_faces_end(WideHudContext context)
{
    HudFaces *faces = &hud_faces[context];
    if (!faces->active) return;
    faces->active = false;
    // Der Spielthread ist hinter die Bildfunktion gesprungen, Kern 2 zeichnet (ganzes Bild oder HUD-Rest): seine Flächen
    // bearbeitet Kern 2 selbst, im Cache des Spielthreads liegt nichts Neues davon.
    if (context == WIDE_HUD_GAME && race_tick_scene_tail_running()) return;
    for (HudListId id = 0; id < HUD_LISTS; ++id) faces->faces += hud_move_new(faces, id, false, context == WIDE_HUD_GAME);
}

// 12.00 (Punkt 91): Eine Liste fasst 1024 Flächen. Ist sie voll (0x48dba0, 0x48dc40), gibt das Spiel sie mitten im Bild aus. Die
// Sprites darin standen bis 11.99 noch in 4:3, weil sie erst nach der Bildfunktion verschoben wurden; Zahlen und Minikarte lagen richtig.
void wide_view_hud_faces_drawing(WideHudContext context, uint32_t face)
{
    HudFaces *faces = &hud_faces[context];
    if (!faces->active || (context == WIDE_HUD_GAME && race_tick_scene_tail_running())) return;
    for (HudListId id = 0; id < HUD_LISTS; ++id) {
        if (face - hud_lists[id].faces >= HUD_FACE_LIMIT * HUD_FACE_BYTES) continue;
        const unsigned moved = hud_move_new(faces, id, true, context == WIDE_HUD_GAME);
        faces->faces += moved;
        faces->early_faces += moved;
    }
}

// ---- Texte und Minikarte: in den Daten vor der Bildfunktion ----

// Schriftliste des Spiels einmal je Bild; die Breiten je Schrift bleiben gespeichert, bis sich ihre Adresse ändert.
static void hud_read_fonts(void)
{
    hud.font_count = 0;
    uint32_t count;
    if (hud_read32(HUD_FONT_COUNT, &count) && count && count <= HUD_FONTS
        && hud_read(HUD_FONT_LIST, hud.font_guests, count * 4)) hud.font_count = count;
}

static const HudFont *hud_font(unsigned index)
{
    if (!hud.font_count) return NULL;
    if (index >= hud.font_count) index = hud.font_count - 1;
    const uint32_t guest = hud.font_guests[index];
    if (!guest) return NULL;
    HudFont *font = &hud.fonts[index];
    if (font->guest == guest) return font->valid ? font : NULL;
    *font = (HudFont){.guest = guest};
    uint8_t header[0x60];
    uint32_t glyphs;
    if (!hud_read(guest, header, sizeof(header))) return NULL;
    memcpy(&glyphs, header + 0x5c, sizeof(glyphs));
    font->first = header[0x5a];
    font->last = header[0x5b];
    font->uppercase_only = font->last < 'a';
    if (!glyphs || font->first > font->last) return NULL;
    static uint8_t metrics[256 * 16];
    const unsigned letters = font->last - font->first + 1u;
    if (!hud_read(glyphs, metrics, letters * 16u)) return NULL;
    for (unsigned letter = 0; letter < letters; ++letter)
        memcpy(&font->advance[font->first + letter], metrics + letter * 16 + 2, sizeof(int16_t));
    font->valid = true;
    return font;
}

// Breite einer Zeile wie swrText_GetStringWidth: Steuerzeichen „~x“ zählen nicht, „~n“ beendet die Zeile.
static int hud_text_width(const HudFont *font, const char *text)
{
    int width = 0;
    while (*text) {
        unsigned letter = (uint8_t)*text++;
        if (letter == '~') {
            if (!*text || *text == 'n') break;
            letter = (uint8_t)*text++;
            if (letter != '~') continue;
        }
        if (!font) {
            width += 6;  // ohne Schriftdaten: mittlere Breite
            continue;
        }
        if (letter == '_') letter = ' ';
        if (font->uppercase_only && letter >= 'a' && letter <= 'z') letter -= 'a' - 'A';
        if (letter >= font->first && letter <= font->last) width += font->advance[letter];
    }
    return width;
}

// Mitte einer Zeichenkette der Textliste im Entwurfsraum. „~c“ zentriert, „~r“ richtet rechts aus (swrText_DrawString),
// „~f“/„~F“ am Anfang wählt die Schrift (swrText_RenderString, „~F“ halbe Größe).
static int hud_text_center(const char *text, int x)
{
    unsigned font = 0;
    bool half = false;
    if (text[0] == '~' && (text[1] == 'f' || text[1] == 'F') && text[2] >= '0' && text[2] <= '9') {
        font = (unsigned)(text[2] - '0');
        half = text[1] == 'F';
        text += 3;
    }
    const HudFont *metrics = hud_font(font);
    for (const char *code = text; code[0] && !(code[0] == '~' && code[1] == 'n'); ++code) {
        if (code[0] != '~' || !code[1]) continue;
        if (code[1] == 'c') return x;
        if (code[1] == 'r') return x - hud_text_width(metrics, code + 2) / (half ? 4 : 2);
        ++code;
    }
    return x + hud_text_width(metrics, text) / (half ? 4 : 2);
}

static void hud_restore_words(uint32_t guest, const uint32_t *before, const uint32_t *after, unsigned words)
{
    uint32_t current[HUD_DOT_LIMIT];
    if (!words || words > HUD_DOT_LIMIT || !hud_read(guest, current, words * 4)) return;
    bool changed = false;
    for (unsigned word = 0; word < words; ++word) {
        // Nur Wörter, die seit dem Verschieben niemand geändert hat.
        if (before[word] != after[word] && current[word] == after[word]) {
            current[word] = before[word];
            changed = true;
        }
    }
    if (changed) uc_mem_write(hud.uc, guest, current, words * 4);
}

static void hud_restore(void)
{
    if (!hud.applied) return;
    hud.applied = false;
    hud_restore_words(HUD_TEXT_XY, hud.text_before, hud.text_after, hud.text_words);
    hud_restore_words(HUD_DOT_XY, hud.dot_before, hud.dot_after, hud.dot_words);
}

static void hud_log_frame(int state, unsigned texts, const char *sides, int dy)
{
    const HudFaces *faces = &hud_faces[WIDE_HUD_GAME];
    char line[768];
    int used = snprintf(line, sizeof(line), "hud_wide_frame state=%d shift=%d top_dy=%d sprite_pages=%u texts=", state,
        hud.distribute ? hud.shift : 0, dy, faces->pages);
    for (unsigned i = 0; i < texts && used < (int)sizeof(line) - 24; ++i) {
        int16_t xy[2];
        memcpy(xy, &hud.text_before[i], sizeof(xy));
        used += snprintf(line + used, sizeof(line) - used, "%d/%d%c,", xy[0], xy[1], sides[i]);
    }
    fprintf(report, "%s dots=%u\n", line, hud.dot_words);
}

static void hud_apply_texts(int state)
{
    const int shift = hud.distribute ? hud.shift : 0;
    // Höhe für die Variante: die Oberkante des Bandes (Sprite 13), wie bei den Sprites.
    int dy = 0;
    if (hud.top_edge) {
        uint8_t band[HUD_SPRITE_BYTES];
        uint32_t count, flags, texture;
        if (hud_read32(HUD_SPRITE_COUNT, &count) && count > SPRITE_BAND
            && hud_read(HUD_SPRITES + SPRITE_BAND * HUD_SPRITE_BYTES, band, sizeof(band))) {
            memcpy(&flags, band + SPRITE_FLAGS, sizeof(flags));
            memcpy(&texture, band + SPRITE_TEXTURE, sizeof(texture));
            const int top = get16(band, SPRITE_Y);
            if ((flags & SPRITE_VISIBLE) && texture && top > TOP_EDGE_MARGIN && top < TOP_BAND_LIMIT) dy = -(top - TOP_EDGE_MARGIN);
        }
    }
    // Textliste 1 (HUD). Liste 2 gehört allein dem Pausenmenü und bleibt, ebenso Texte mit Ausschnitt und die Zeilen des
    // Pausenmenüs in Liste 1 (enden mit Zeilenumbruch).
    unsigned texts = 0;
    char sides[HUD_TEXT_LIMIT];
    uint32_t clipped[HUD_TEXT_LIMIT], count;
    if (hud_read32(HUD_TEXT_COUNT, &count) && count) {
        texts = count < HUD_TEXT_LIMIT ? count : HUD_TEXT_LIMIT;
        if (!hud_read(HUD_TEXT_XY, hud.text_before, texts * 4) || !hud_read(HUD_TEXT_CLIPPED, clipped, texts * 4)
            || !hud_read(HUD_TEXT_STRINGS, hud.strings, texts * HUD_TEXT_BYTES)) texts = 0;
    }
    if (texts) hud_read_fonts();
    for (unsigned i = 0; i < texts; ++i) {
        int16_t xy[2];
        memcpy(xy, &hud.text_before[i], sizeof(xy));
        char *text = hud.strings[i];
        text[HUD_TEXT_BYTES - 1] = 0;
        const size_t length = strlen(text);
        int side = 0;
        sides[i] = '-';
        if (clipped[i] || !length || text[length - 1] == '\n') {
            hud.text_after[i] = hud.text_before[i];
            continue;
        }
        // Platzierung nach dem Ziel: „~f2~r~s1“ und gleich danach „st“ eine Stelle weiter. Beide gleiten von links in die Mitte
        // und bleiben mittig, sonst spränge das Paar beim Gleiten über die Drittelgrenze.
        int16_t next[2] = {0, 0};
        if (i + 1 < texts) memcpy(next, &hud.text_before[i + 1], sizeof(next));
        const bool banner = strstr(text, "~r") && i + 1 < texts && next[0] == xy[0] + 1 && next[1] == xy[1];
        if (banner) {
            sides[i] = 'B';
        } else if (i > 0 && sides[i - 1] == 'B') {
            sides[i] = 'b';
        } else {
            side = hud_side((float)hud_text_center(text, xy[0]));
            sides[i] = side < 0 ? 'L' : side > 0 ? 'R' : 'M';
            ++hud.texts[side + 1];
        }
        xy[0] = (int16_t)(xy[0] + side * shift);
        if (dy && xy[1] >= 0 && xy[1] < TOP_BAR_LIMIT) xy[1] = (int16_t)(xy[1] + dy);
        memcpy(&hud.text_after[i], xy, sizeof(xy));
    }
    hud.text_words = 0;
    if (texts && memcmp(hud.text_before, hud.text_after, texts * 4)
        && uc_mem_write(hud.uc, HUD_TEXT_XY, hud.text_after, texts * 4) == UC_ERR_OK) hud.text_words = texts;

    // Minikarte: alle Punkte gehören zu einem Element rechts (Mitte bei x = 264).
    unsigned dots = 0;
    if (shift && hud_read32(HUD_DOT_COUNT, &count) && count) {
        dots = count < HUD_DOT_LIMIT ? count : HUD_DOT_LIMIT;
        if (!hud_read(HUD_DOT_XY, hud.dot_before, dots * 4)) dots = 0;
    }
    for (unsigned i = 0; i < dots; ++i) {
        int16_t xy[2];
        memcpy(xy, &hud.dot_before[i], sizeof(xy));
        xy[0] = (int16_t)(xy[0] + shift);
        memcpy(&hud.dot_after[i], xy, sizeof(xy));
    }
    hud.dot_words = dots && uc_mem_write(hud.uc, HUD_DOT_XY, hud.dot_after, dots * 4) == UC_ERR_OK ? dots : 0;

    hud.applied = hud.text_words || hud.dot_words;
    hud.dots += hud.dot_words;
    if (state != hud.logged_state && report) {
        hud.logged_state = state;
        hud_log_frame(state, texts, sides, dy);
    }
}

static void hud_frame_enter(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)uc;
    (void)address;
    (void)size;
    (void)user;
    // Wurde der Rücksprung nicht gesehen (ein anderer Haken hielt dort an), jetzt zurücksetzen, bevor neu verschoben wird.
    if (hud.applied) {
        ++hud.restored_late;
        hud_restore();
    }
    uint32_t state, hud_mode;
    hud_track_teardown();
    if (!hud_race(&state, &hud_mode)) {
        hud_faces[WIDE_HUD_GAME].active = false;
        if (hud.racing && report) {
            const HudFaces *game = &hud_faces[WIDE_HUD_GAME], *worker = &hud_faces[WIDE_HUD_WORKER];
            fprintf(report, "hud_wide_race race=%u frames=%u texts_left=%u texts_middle=%u texts_right=%u dots=%u"
                " sprite_frames=%u/%u sprite_faces=%u/%u early_faces=%u/%u restored_late=%u\n", hud.races, hud.frames, hud.texts[0], hud.texts[1],
                hud.texts[2], hud.dots, game->planned, worker->planned, game->faces, worker->faces,
                game->early_faces, worker->early_faces, hud.restored_late);
        }
        hud.racing = false;
        return;
    }
    if (!hud.racing) {
        hud.racing = true;
        hud.logged_state = -1;
        ++hud.races;
        hud.frames = hud.restored_late = hud.dots = 0;
        memset(hud.texts, 0, sizeof(hud.texts));
        for (unsigned context = 0; context < WIDE_HUD_CONTEXTS; ++context) {
            hud_faces[context].planned = hud_faces[context].faces = hud_faces[context].early_faces = 0;
        }
    }
    ++hud.frames;
    // Sprites: Plan für den Fall, dass die Bildfunktion hier auf dem Spielthread läuft (sonst bleibt der Cache unverändert
    // und wide_view_hud_faces_end findet keine neuen Flächen).
    wide_view_hud_faces_begin(WIDE_HUD_GAME);
    hud_apply_texts((int)state);
}

static void hud_frame_leave(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)uc;
    (void)address;
    (void)size;
    (void)user;
    wide_view_hud_faces_end(WIDE_HUD_GAME);
    hud_restore();
}

void wide_view_hud_install(uc_engine *uc, bool distribute, bool top_edge, FILE *log)
{
    report = log;
    const float margin = vita_graphics_wide_margin();
    hud.uc = uc;
    hud.shift = (int)lroundf(margin * 0.5f);
    hud.distribute = distribute && hud.shift > 0;
    hud.top_edge = top_edge;
    static const uint8_t frame_entry[] = {0x51, 0xa1, 0x00, 0xc6, 0x50};
    static const uint8_t frame_call[] = {0xe8, 0x91, 0xe2, 0x03, 0x00};
    uint8_t entry[sizeof(frame_entry)], call[sizeof(frame_call)];
    uc_hook hook;
    const bool wanted = hud.distribute || hud.top_edge;
    const bool ready = !wanted || (uc_mem_read(uc, HUD_FRAME, entry, sizeof(entry)) == UC_ERR_OK
        && !memcmp(entry, frame_entry, sizeof(entry))
        && uc_mem_read(uc, HUD_FRAME_RETURN - sizeof(call), call, sizeof(call)) == UC_ERR_OK
        && !memcmp(call, frame_call, sizeof(call))
        // Vor den Haken von race_tick.c: Hält einer davon an der Bildfunktion an, laufen spätere Haken nicht mehr.
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, hud_frame_enter, NULL, HUD_FRAME, HUD_FRAME) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, hud_frame_leave, NULL, HUD_FRAME_RETURN, HUD_FRAME_RETURN) == UC_ERR_OK);
    if (!ready) hud.distribute = hud.top_edge = false;
    fprintf(log, "hud_wide=%u offset=%.2f shift=%d top_edge=%u%s\n", hud.distribute, (double)margin, hud.shift,
        hud.top_edge, ready ? "" : " error=hook");
}
