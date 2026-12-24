#ifndef VITA_WIN32_WINDOW_H
#define VITA_WIN32_WINDOW_H

#include <stdbool.h>
#include <stdint.h>
#include <unicorn/unicorn.h>

enum {
    WIN32_WINDOW_SCRATCH = 0x32000000,
    WIN32_DESKTOP_WIDTH = 960,
    WIN32_DESKTOP_HEIGHT = 544,
    WIN32_WM_CREATE = 1,
    WIN32_WM_PAINT = 0x0f,
    WIN32_WM_SHOWWINDOW = 0x18,
    WIN32_WM_NCCREATE = 0x81,
    WIN32_WM_KEYDOWN = 0x100,
    WIN32_WM_KEYUP = 0x101,
    WIN32_FONT_COUNT = 8,
};

typedef enum {
    WIN32_WINDOW_LOAD_ICON = 1,
    WIN32_WINDOW_LOAD_CURSOR,
    WIN32_WINDOW_GET_STOCK_OBJECT,
    WIN32_WINDOW_CREATE_FONT,
    WIN32_WINDOW_DELETE_OBJECT,
    WIN32_WINDOW_REGISTER_CLASS,
    WIN32_WINDOW_FIND,
    WIN32_WINDOW_GET_SYSTEM_METRICS,
    WIN32_WINDOW_CREATE,
    WIN32_WINDOW_SHOW,
    WIN32_WINDOW_UPDATE,
    WIN32_WINDOW_DEFAULT_PROC,
    WIN32_WINDOW_INIT_COMMON_CONTROLS,
    WIN32_WINDOW_SET_POS,
    WIN32_WINDOW_GET_KEY_NAME,
    WIN32_WINDOW_PEEK_MESSAGE,
    WIN32_WINDOW_GET_CURSOR_POS,
    WIN32_WINDOW_SET_CURSOR_POS,
    WIN32_WINDOW_MAP_VIRTUAL_KEY,
} Win32WindowCall;

typedef enum {
    WIN32_WINDOW_NO_CALLBACK,
    WIN32_WINDOW_CREATE_CALLBACK,
    WIN32_WINDOW_SHOW_CALLBACK,
    WIN32_WINDOW_PAINT_CALLBACK,
    WIN32_WINDOW_KEY_CALLBACK,  // text_value goes down and up as a key
    WIN32_WINDOW_TEXT_CALLBACK,  // the text field text_value lets go of the keyboard
    WIN32_WINDOW_KEY_DOWN_CALLBACK,  // text_value goes down; the next call lets it go
    WIN32_WINDOW_KEY_UP_CALLBACK,
} Win32WindowCallback;

typedef struct {
    bool used;
    uint32_t attributes[13];
    char face[32];
} Win32Font;

typedef struct {
    uint32_t instance;
    uint32_t procedure;
    uint32_t handle;
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    int32_t cursor_x, cursor_y;
    int32_t cursor_width, cursor_height;
    uint64_t last_cursor_poll;
    uint32_t text_value;
    uint64_t parked_until;
    uint32_t menu_key, menu_step; // direction key that is down in the 2D menu, and the one just let go
    uint32_t menu_scripted; // D-pad of the scripted menu test in the last picture
    unsigned menu_skipped;
    uint64_t menu_repeat;
    bool menu_gui, menu_dialog;
    uint32_t menu_page; // with the pointer position that belongs to it, for the way back from a dialog
    int32_t menu_x, menu_y;
    bool wants_visible;
    bool visible;
    bool needs_paint;
    bool quit_menu_probe;
    char class_name[128];
    char title[128];
    Win32Font fonts[WIN32_FONT_COUNT];
} Win32Window;

bool win32_window_call(uc_engine *uc, Win32Window *window, Win32WindowCall call,
    const uint32_t *args, uint32_t *result, Win32WindowCallback *callback);

#endif
