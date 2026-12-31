#include "font_pages.h"

#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <stdlib.h>
#include <string.h>

// Punkt 52 (18. Dezember 2026, marker font-smooth; default since 11.02, marker font-smooth-off): the five bitmap fonts of the game (swrText, registered at 0x42d870: 0x4bf918,
// 0x4bf8b0, 0x4bf848, 0x4bf980, 0x4bf7e0) keep their glyphs in pages of 64 × 128 points with 16 grey levels (+4 page count,
// +8 page pointers, 4 bits per point, high nibble first). On the Vita one point covers 544 / 240 = 2.27 pixels, so the
// bilinear filter blurs the letters. When the game uploads such a page, the port puts in a page of twice the size: Catmull-Rom
// interpolation, then the edge around half coverage drawn together (tools/auswertung/schrift-bilder.py shows the same on the PC).
// Only textures whose 4-bit plane equals a page of the EXE are replaced; the smoothed page replaces that plane, the other
// planes are scaled point by point.
enum { WIDTH = 64, HEIGHT = 128, FACTOR = 2, PAGES = 7, POINTS = WIDTH * HEIGHT };
static const uint32_t fonts[] = {0x4bf918, 0x4bf8b0, 0x4bf848, 0x4bf980, 0x4bf7e0};
static uint8_t pages[PAGES][POINTS];
static uint16_t *smoothed[PAGES];
static unsigned page_count, replaced;
static bool enabled, dash_ready;
static FILE *report;
// 11.03 (Punkt 52 b, user's choice of 18. Dezember): the edge is drawn over 0.30 instead of 0.18 of the coverage range, about
// one screen pixel of anti-aliasing (0.18 left stairs on slanted strokes). ux0:/data/SW_RACER/font-edge.txt (hundredths, stays
// on the card) sets another width for trials, from 5 to 60.
static float edge = 0.30f;

// 11.62: the hyphen of the smallest font with letters is three points wide and looks like a dot in the version line of the main menu. The
// letter @ of this font is empty; it becomes a dash as wide as the bars of the letters, in an empty place of the page. Only the version
// line uses it (race_drive.c draw_version_line, release/make_livearea.py draws the same).
static void add_dash(uc_engine *uc)
{
    enum { FONT = 0x4bf918, FONT_PAGE = 0x4bc620, GLYPHS = 0x4bee40, COLUMN = 2, ROW = 113, BYTES = 3 };
    static const uint8_t rows[2][BYTES] = {{0xff, 0xff, 0xf0}, {0x55, 0x55, 0x50}}, empty[BYTES];
    static const int16_t empty_letter[8] = {0, 8, 0, 0, -1, -1, -1, 15}, dash[8] = {0, 8, -3, -1, COLUMN, ROW, 5, 2};
    const uint32_t letter = GLYPHS + 16 * (FONT_PAGES_DASH - ' '), place = FONT_PAGE + (ROW * WIDTH + COLUMN) / 2;
    uint32_t page = 0, glyphs = 0;
    int16_t old_letter[8];
    uint8_t old[2][BYTES];
    bool fits = uc_mem_read(uc, FONT + 8, &page, sizeof(page)) == UC_ERR_OK && page == FONT_PAGE
        && uc_mem_read(uc, FONT + 0x5c, &glyphs, sizeof(glyphs)) == UC_ERR_OK && glyphs == GLYPHS
        && uc_mem_read(uc, letter, old_letter, sizeof(old_letter)) == UC_ERR_OK && !memcmp(old_letter, empty_letter, sizeof(old_letter));
    for (unsigned i = 0; fits && i < 2; ++i)
        fits = uc_mem_read(uc, place + i * WIDTH / 2, old[i], BYTES) == UC_ERR_OK && !memcmp(old[i], empty, BYTES);
    for (unsigned i = 0; fits && i < 2; ++i) fits = uc_mem_write(uc, place + i * WIDTH / 2, rows[i], BYTES) == UC_ERR_OK;
    dash_ready = fits && uc_mem_write(uc, letter, dash, sizeof(dash)) == UC_ERR_OK;
    fprintf(report, "font_dash=%u\n", dash_ready);
}

bool font_pages_dash(void)
{
    return dash_ready;
}

void font_pages_load(uc_engine *uc, FILE *log)
{
    report = log;
    add_dash(uc);
    // 11.02: on by default for the user's look on the Slim; marker font-smooth-off shows the original pages for one start.
    sceIoRemove("ux0:/data/SW_RACER/font-smooth.txt");  // opt-in marker of 10.93
    enabled = sceIoRemove("ux0:/data/SW_RACER/font-smooth-off.txt") < 0;
    if (!enabled) {
        fputs("font_smooth=off\n", log);
        return;
    }
    for (unsigned font = 0; font < sizeof(fonts) / sizeof(*fonts); ++font) {
        uint32_t count = 0, pointers[4];
        if (uc_mem_read(uc, fonts[font] + 4, &count, sizeof(count)) != UC_ERR_OK || !count || count > 4
            || uc_mem_read(uc, fonts[font] + 8, pointers, count * sizeof(*pointers)) != UC_ERR_OK) continue;
        for (unsigned i = 0; i < count && page_count < PAGES; ++i) {
            static uint8_t packed[POINTS / 2];
            if (uc_mem_read(uc, pointers[i], packed, sizeof(packed)) != UC_ERR_OK) continue;
            for (unsigned k = 0; k < POINTS / 2; ++k) {
                pages[page_count][2 * k] = packed[k] >> 4;
                pages[page_count][2 * k + 1] = packed[k] & 15;
            }
            ++page_count;
        }
    }
    FILE *setting = fopen("ux0:/data/SW_RACER/font-edge.txt", "r");
    if (setting) {
        int hundredths = 0;
        if (fscanf(setting, "%d", &hundredths) == 1 && hundredths >= 5 && hundredths <= 60) edge = hundredths / 100.0f;
        fclose(setting);
    }
    fprintf(log, "font_smooth=on pages=%u factor=%u edge=%.2f\n", page_count, FACTOR, (double)edge);
}

static float catmull(const float w[4], const float v[4])
{
    return w[0] * v[0] + w[1] * v[1] + w[2] * v[2] + w[3] * v[3];
}

static void weights(float t, float w[4])
{
    w[0] = ((-t + 2) * t - 1) * t / 2;
    w[1] = ((3 * t - 5) * t * t + 2) / 2;
    w[2] = ((-3 * t + 4) * t + 1) * t / 2;
    w[3] = (t - 1) * t * t / 2;
}

static uint8_t point(const uint8_t *page, int x, int y)
{
    x = x < 0 ? 0 : x >= WIDTH ? WIDTH - 1 : x;
    y = y < 0 ? 0 : y >= HEIGHT ? HEIGHT - 1 : y;
    return page[y * WIDTH + x];
}

// Smoothed nibble (0–15) of one point of the doubled page.
static unsigned smooth_point(const uint8_t *page, unsigned x, unsigned y)
{
    const float sx = (x + 0.5f) / FACTOR - 0.5f, sy = (y + 0.5f) / FACTOR - 0.5f;
    const int x0 = (int)(sx + 8) - 8, y0 = (int)(sy + 8) - 8;
    float wx[4], wy[4], rows[4];
    weights(sx - x0, wx);
    weights(sy - y0, wy);
    for (int j = 0; j < 4; ++j) {
        const float v[4] = {point(page, x0 - 1, y0 - 1 + j) / 15.0f, point(page, x0, y0 - 1 + j) / 15.0f,
            point(page, x0 + 1, y0 - 1 + j) / 15.0f, point(page, x0 + 2, y0 - 1 + j) / 15.0f};
        rows[j] = catmull(wx, v);
    }
    const float value = catmull(wy, rows);
    float t = (value - 0.5f + edge) / (2 * edge);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return (unsigned)(t * t * (3 - 2 * t) * 15.0f + 0.5f);
}

const uint16_t *font_pages_replace(const uint16_t *pixels, unsigned width, unsigned height, unsigned *out_width,
    unsigned *out_height)
{
    if (!enabled || width != WIDTH || height != HEIGHT || !pixels) return NULL;
    for (unsigned page = 0; page < page_count; ++page) {
        unsigned planes = 0;
        for (unsigned shift = 0; shift < 16; shift += 4) {
            unsigned k = 0;
            while (k < POINTS && ((pixels[k] >> shift) & 15) == pages[page][k]) ++k;
            if (k == POINTS) planes |= 15u << shift;
        }
        if (!planes) continue;
        if (!smoothed[page]) {
            const uint64_t started = sceKernelGetProcessTimeWide();
            uint16_t *big = malloc(POINTS * FACTOR * FACTOR * sizeof(*big));
            if (!big) return NULL;
            for (unsigned y = 0; y < HEIGHT * FACTOR; ++y) {
                for (unsigned x = 0; x < WIDTH * FACTOR; ++x) {
                    const uint16_t near = pixels[(y / FACTOR) * WIDTH + x / FACTOR];
                    const unsigned value = smooth_point(pages[page], x, y);
                    const uint16_t spread = (uint16_t)(value * 0x1111u);
                    big[y * WIDTH * FACTOR + x] = (uint16_t)((near & ~planes) | (spread & planes));
                }
            }
            smoothed[page] = big;
            if (report) fprintf(report, "font_smooth_page page=%u planes=%04x us=%llu\n", page, planes,
                (unsigned long long)(sceKernelGetProcessTimeWide() - started));
        }
        ++replaced;
        *out_width = WIDTH * FACTOR;
        *out_height = HEIGHT * FACTOR;
        return smoothed[page];
    }
    return NULL;
}
