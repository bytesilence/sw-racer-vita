#ifndef VITA_GOG_MENU_TEXT_H
#define VITA_GOG_MENU_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// 11.79 (Punkt 78, first try 11.75): in every picture the menu page draws itself first and queues the texts of its buttons, then the tick
// of the scene runs, and at last the queue is drawn. Two pictures in a row show "BACK" and "OK" over a new scene, without their frames:
// 1. The tick changes the scene (swrObjHang_SetMenuState 0x454d40) and hides all sprites, but the texts are queued already.
// 2. In the next picture the page queues them once more, and only then the first tick of the new scene hides the buttons (0x440d50).
// The original does so as well. A picture of 16 ms on a PC, a visible flash on the Vita, where the first pictures of a scene take longer.
// The port takes the texts out of the queue right before it is drawn. Marker menu-page-texts-original: as the original.
enum { MENU_TEXT_ENTRIES = 128, MENU_TEXT_BUTTONS = 2 };

typedef struct {
    bool (*read)(uint32_t address, void *out, size_t bytes);
    bool (*write)(uint32_t address, const void *in, size_t bytes);
} MenuTextHost;

// One picture. drawn: the scene when the last queue was drawn; begin: before the tick.
typedef struct {
    bool open;
    int32_t drawn, before, begin;
    unsigned queued, all, dropped;
    uint32_t button[MENU_TEXT_BUTTONS];  // "OK" and "BACK" of the page, 0: not visible when the page drew itself
} MenuTextPicture;

unsigned menu_text_count(const MenuTextHost *host);
// Takes the first `old` texts out and moves the others up, with their places, colours and borders. The number left.
unsigned menu_text_drop(const MenuTextHost *host, unsigned old);

// Before the tick of the scene, with the texts of the page in the queue.
void menu_text_begin(MenuTextPicture *picture, const MenuTextHost *host, int32_t screen);
// Before the queue is drawn: the number of its first texts that belong to buttons or a scene that is gone. The same picture may ask twice.
unsigned menu_text_outdated(MenuTextPicture *picture, const MenuTextHost *host, int32_t screen);

#endif
