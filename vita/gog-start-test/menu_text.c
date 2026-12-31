#include "menu_text.h"

// The queue of swrText_CreateEntry (0x4503e0), drawn and emptied by swrText_RenderEntries1 (0x450100). Border: a clipping rectangle, only
// valid with its switch, which the menu clears once per picture before it draws (0x4502f0).
enum { COUNT = 0x50c750 };
static const struct { uint32_t base; unsigned bytes; } parts[] = {
    {0xe2c380, 128},  // text
    {0xe34860, 4},    // place
    {0xe2b480, 4},    // colour
    {0xe2b680, 16},   // border
    {0xe2be80, 4},    // its switch
};
enum { PARTS = sizeof(parts) / sizeof(parts[0]), SWITCH = PARTS - 1 };

unsigned menu_text_count(const MenuTextHost *host)
{
    uint32_t count;
    return host->read(COUNT, &count, sizeof(count)) && count <= MENU_TEXT_ENTRIES ? count : 0;
}

unsigned menu_text_drop(const MenuTextHost *host, unsigned old)
{
    const unsigned count = menu_text_count(host);
    if (old > count) old = count;
    if (!old) return count;
    for (unsigned i = old; i < count; ++i) {
        for (unsigned part = 0; part < PARTS; ++part) {
            uint8_t entry[128];
            if (host->read(parts[part].base + i * parts[part].bytes, entry, parts[part].bytes))
                host->write(parts[part].base + (i - old) * parts[part].bytes, entry, parts[part].bytes);
        }
    }
    // A text queued after this one has no border of its own unless it sets one.
    static const uint32_t off = 0;
    for (unsigned i = count - old; i < count; ++i) host->write(parts[SWITCH].base + i * parts[SWITCH].bytes, &off, sizeof(off));
    const uint32_t left = count - old;
    host->write(COUNT, &left, sizeof(left));
    return left;
}

static uint32_t word(const MenuTextHost *host, uint32_t address)
{
    uint32_t value;
    return address && host->read(address, &value, sizeof(value)) ? value : 0;
}

// The page the menu shows (0x411810) and an element of it by its number, as swrUI_GetById (0x414d90) finds it.
enum { PAGE_STACK = 0x4d8110, PAGE_DEPTH = 0x4d87a4, PAGES = 21, OK_BUTTON = 2, BACK_BUTTON = 4 };
enum { NEXT = 4, PARENT = 8, CHILD = 0xc, KIND = 0x18, NUMBER = 0x1c, FLAGS = 0x20, VISIBLE = 0x40, KIND_SKIPPED = 0xc };
enum { LEVELS = 8, MOST = 128 };  // bounds of the search

static uint32_t element(const MenuTextHost *host, uint32_t root, uint32_t number, unsigned level, unsigned *left)
{
    if (word(host, root + NUMBER) == number) return root;
    for (uint32_t child = word(host, root + CHILD); child && *left; child = word(host, child + NEXT)) {
        --*left;
        if (word(host, child + KIND) == KIND_SKIPPED) continue;
        const uint32_t found = level < LEVELS && word(host, child + CHILD) ? element(host, child, number, level + 1, left) : 0;
        if (found) return found;
        if (word(host, child + NUMBER) == number) return child;
    }
    return 0;
}

// Drawn is what is visible itself and in all its parents (swrUI_IsElementVisible 0x414e80).
static bool visible(const MenuTextHost *host, uint32_t at)
{
    if (!at) return false;
    for (unsigned level = 0; at && level < 2 * LEVELS; ++level, at = word(host, at + PARENT)) {
        if (!(word(host, at + FLAGS) & VISIBLE)) return false;
    }
    return true;
}

void menu_text_begin(MenuTextPicture *picture, const MenuTextHost *host, int32_t screen)
{
    static const uint32_t numbers[MENU_TEXT_BUTTONS] = {OK_BUTTON, BACK_BUTTON};
    const int32_t before = picture->drawn;
    *picture = (MenuTextPicture){.open = true, .drawn = before, .before = before, .begin = screen, .queued = menu_text_count(host)};
    const uint32_t depth = word(host, PAGE_DEPTH), page = depth < PAGES ? word(host, PAGE_STACK + 4 * depth) : 0;
    for (unsigned i = 0; page && picture->queued && i < MENU_TEXT_BUTTONS; ++i) {
        unsigned left = MOST;
        const uint32_t button = element(host, page, numbers[i], 0, &left);
        if (visible(host, button)) picture->button[i] = button;
    }
}

unsigned menu_text_outdated(MenuTextPicture *picture, const MenuTextHost *host, int32_t screen)
{
    if (!picture->open) return 0;
    const unsigned all = menu_text_count(host);
    // Asked again: the memory was set back in between (frame_gap.c compares its first pictures), or the texts are out already.
    if (picture->dropped) return all == picture->all ? picture->dropped : 0;
    unsigned old = 0;
    if (picture->before >= 0 && picture->begin >= 0 && screen >= 0) {
        // The scene changed in its tick: all texts are of the old one. Before it: those of the page.
        if (picture->begin != screen) old = all;
        else if (picture->before != screen) old = picture->queued;
        for (unsigned i = 0; !old && i < MENU_TEXT_BUTTONS; ++i) {
            if (picture->button[i] && !visible(host, picture->button[i])) old = picture->queued;
        }
    }
    picture->drawn = screen;
    picture->all = all;
    return picture->dropped = old < all ? old : all;
}
