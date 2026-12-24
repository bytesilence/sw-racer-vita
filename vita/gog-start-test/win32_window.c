#include "win32_window.h"
#if VITA_GOG_RACE_PLAY
#include "text_entry.h"
#endif

#if VITA_GOG_RACE_PLAY
#include "race_drive.h"
#include "win32_input.h"
#endif

#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <stddef.h>
#include <string.h>

enum {
    DEFAULT_RESOURCE_ID = 32512,
    BLACK_BRUSH = 4,
    WINDOW_CLASS_ATOM = 0xc000,
    ICON_HANDLE = 0x71000001,
    CURSOR_HANDLE = 0x71000002,
    BRUSH_HANDLE = 0x71000003,
    TOP_LEVEL_WINDOW = 0x71000004,
    FONT_HANDLE_BASE = 0x71000100,
    WINDOW_STYLE_VISIBLE = 0x10000000,
    WM_ERASEBKGND = 0x14,
    SWP_NOSIZE = 1,
    SWP_NOMOVE = 2,
    MENU_DIRECTIONS = SCE_CTRL_UP | SCE_CTRL_RIGHT | SCE_CTRL_DOWN | SCE_CTRL_LEFT,
    MENU_REPEAT_DELAY = 400000,
    MENU_REPEAT_INTERVAL = 150000,
    MENU_SKIP_LIMIT = 8,
};

static bool read_string(uc_engine *uc, uint32_t address, char *out, size_t capacity)
{
    if (address == 0) {
        return false;
    }
    for (size_t i = 0; i < capacity; ++i) {
        if (uc_mem_read(uc, (uint64_t)address + i, &out[i], 1) != UC_ERR_OK) {
            return false;
        }
        if (out[i] == '\0') {
            return true;
        }
    }
    return false;
}

static bool strings_equal_ignore_case(const char *left, const char *right)
{
    for (;; ++left, ++right) {
        unsigned char a = (unsigned char)*left, b = (unsigned char)*right;
        if (a >= 'A' && a <= 'Z') {
            a += 'a' - 'A';
        }
        if (b >= 'A' && b <= 'Z') {
            b += 'a' - 'A';
        }
        if (a != b || a == 0) {
            return a == b;
        }
    }
}

static bool matches_class(uc_engine *uc, const Win32Window *window, uint32_t selector)
{
    char name[sizeof(window->class_name)];
    if (window->procedure == 0) {
        return false;
    }
    if (selector <= UINT16_MAX) {
        return selector == WINDOW_CLASS_ATOM;
    }
    return read_string(uc, selector, name, sizeof(name))
        && strings_equal_ignore_case(name, window->class_name);
}

static uint32_t register_class(uc_engine *uc, Win32Window *window, uint32_t address)
{
    uint32_t fields[12];
    char name[sizeof(window->class_name)];
    if (window->procedure != 0 || uc_mem_read(uc, address, fields, sizeof(fields)) != UC_ERR_OK
        || fields[0] != sizeof(fields) || fields[2] == 0
        || !read_string(uc, fields[10], name, sizeof(name)) || name[0] == '\0') {
        return 0;
    }
    memcpy(window->class_name, name, strlen(name) + 1);
    window->procedure = fields[2];
    window->instance = fields[5];
    return WINDOW_CLASS_ATOM;
}

static uint32_t system_metric(uint32_t index)
{
    switch (index) {
    case 0: // SM_CXSCREEN
        return WIN32_DESKTOP_WIDTH;
    case 1: // SM_CYSCREEN
        return WIN32_DESKTOP_HEIGHT;
    case 15: // SM_CYMENU
        return 19;
    case 32: // SM_CXFRAME
        return 4;
    default:
        return 0;
    }
}

static uint32_t create_font(uc_engine *uc, Win32Window *window, const uint32_t *args)
{
    Win32Font font = {.used = true};
    if (args[13] != 0 && !read_string(uc, args[13], font.face, sizeof(font.face))) {
        return 0;
    }
    memcpy(font.attributes, args, sizeof(font.attributes));
    for (unsigned index = 0; index < WIN32_FONT_COUNT; ++index) {
        if (!window->fonts[index].used) {
            window->fonts[index] = font;
            return FONT_HANDLE_BASE + index;
        }
    }
    return 0;
}

static uint32_t key_name(uc_engine *uc, const uint32_t *args)
{
    static const char *const names[256] = {
        [0x01] = "Esc", [0x02] = "1", [0x03] = "2", [0x04] = "3", [0x05] = "4", [0x06] = "5",
        [0x07] = "6", [0x08] = "7", [0x09] = "8", [0x0a] = "9", [0x0b] = "0", [0x0e] = "Backspace",
        [0x0f] = "Tab", [0x10] = "Q", [0x11] = "W", [0x12] = "E", [0x13] = "R", [0x14] = "T",
        [0x15] = "Y", [0x16] = "U", [0x17] = "I", [0x18] = "O", [0x19] = "P",
        [0x1c] = "Enter", [0x1d] = "Left Ctrl", [0x1e] = "A", [0x1f] = "S", [0x20] = "D",
        [0x21] = "F", [0x22] = "G", [0x23] = "H", [0x24] = "J", [0x25] = "K", [0x26] = "L",
        [0x29] = "Tilde", [0x2a] = "Left Shift", [0x2c] = "Z", [0x2d] = "X", [0x2e] = "C",
        [0x2f] = "V", [0x30] = "B", [0x31] = "N", [0x32] = "M", [0x36] = "Right Shift",
        [0x39] = "Space", [0x3b] = "F1", [0x3c] = "F2", [0x3d] = "F3", [0x3e] = "F4", [0x3f] = "F5",
        [0x40] = "F6", [0x41] = "F7", [0x42] = "F8", [0x43] = "F9", [0x44] = "F10",
        [0x47] = "Num 7", [0x48] = "Num 8", [0x49] = "Num 9", [0x4b] = "Num 4",
        [0x4c] = "Num 5", [0x4d] = "Num 6", [0x4f] = "Num 1", [0x50] = "Num 2",
        [0x51] = "Num 3", [0x52] = "Num 0", [0x57] = "F11", [0x58] = "F12",
        [0x9c] = "Num Enter", [0x9d] = "Right Ctrl", [0xc5] = "Pause",
        [0xc7] = "Home", [0xc8] = "Up", [0xc9] = "Page Up", [0xcb] = "Left",
        [0xcd] = "Right", [0xcf] = "End", [0xd0] = "Down", [0xd1] = "Page Down",
        [0xd2] = "Insert", [0xd3] = "Delete",
    };
    if (args[1] == 0 || args[2] == 0 || args[2] > INT32_MAX) {
        return 0;
    }
    unsigned code = ((args[0] >> 16) & 127) | ((args[0] >> 17) & 128);
    const char *name = names[code] == NULL ? "" : names[code];
    char buffer[20];
    size_t length = strlen(name);
    if (length >= args[2]) {
        length = args[2] - 1;
    }
    memcpy(buffer, name, length);
    buffer[length] = '\0';
    return uc_mem_write(uc, args[1], buffer, length + 1) == UC_ERR_OK ? (uint32_t)length : 0;
}

static uint32_t create_window(uc_engine *uc, Win32Window *window, const uint32_t *args)
{
    if (window->handle != 0 || !matches_class(uc, window, args[1])
        || args[8] != 0 || args[10] != window->instance || args[6] > INT32_MAX || args[7] > INT32_MAX) {
        return 0;
    }
    if (args[2] != 0 && !read_string(uc, args[2], window->title, sizeof(window->title))) {
        return 0;
    }
    if (args[2] == 0) {
        window->title[0] = '\0';
    }
    // CREATESTRUCTA is delivered to both WM_NCCREATE and WM_CREATE.
    const uint32_t create[] = {args[11], args[10], args[9], args[8], args[7], args[6],
        args[5], args[4], args[3], args[2], args[1], args[0]};
    if (uc_mem_write(uc, WIN32_WINDOW_SCRATCH, create, sizeof(create)) != UC_ERR_OK) {
        return 0;
    }
    window->x = (int32_t)args[4];
    window->y = (int32_t)args[5];
    window->width = (int32_t)args[6];
    window->height = (int32_t)args[7];
    window->cursor_x = window->width / 2;
    window->cursor_y = window->height / 2;
    window->wants_visible = (args[3] & WINDOW_STYLE_VISIBLE) != 0;
    window->needs_paint = true;
    window->handle = TOP_LEVEL_WINDOW;
    return window->handle;
}

static int32_t cursor_coordinate(int32_t position, int direction, int32_t distance, int32_t extent)
{
    int64_t next = (int64_t)position + direction * distance;
    if (next < 0) {
        return 0;
    }
    return next < extent ? (int32_t)next : extent - 1;
}

static void move_menu_cursor(Win32Window *window)
{
    uint64_t now = sceKernelGetProcessTimeWide();
    uint64_t elapsed = now - window->last_cursor_poll;
    window->last_cursor_poll = now;
    if (window->cursor_width <= 0 || window->cursor_height <= 0) return;
    uint32_t buttons;
#if VITA_GOG_RACE_PLAY
    if (!race_drive_menu_cursor_buttons(&buttons))
#endif
    {
        SceCtrlData pad;
        if (sceCtrlPeekBufferPositive(0, &pad, 1) <= 0) return;
#if VITA_GOG_RACE_PLAY
        text_entry_filter_pad(&pad);
#endif
        buttons = pad.buttons;
    }
    const int dx = ((buttons & SCE_CTRL_RIGHT) != 0) - ((buttons & SCE_CTRL_LEFT) != 0);
    const int dy = ((buttons & SCE_CTRL_DOWN) != 0) - ((buttons & SCE_CTRL_UP) != 0);
    if (dx == 0 && dy == 0) {
        return;
    }
    // Cap movement per poll so a slow frame does not jump over menu items.
    int32_t distance = (int32_t)((elapsed > 135000 ? 135000 : elapsed) * 200 / 1000000);
    window->cursor_x = cursor_coordinate(window->cursor_x, dx, distance, window->cursor_width);
    window->cursor_y = cursor_coordinate(window->cursor_y, dy, distance, window->cursor_height);
}

#if VITA_GOG_RACE_PLAY
static uint32_t guest_word(uc_engine *uc, uint32_t address)
{
    uint32_t value = 0;
    uc_mem_read(uc, address, &value, sizeof(value));
    return value;
}

enum { TEXT_ACTIVE = 0x004d87c8, MOUSE_CAPTURE = 0x004d8790, FOCUSED_ELEMENT = 0x004d8794,
    PAGE_STACK = 0x004d8110, PAGE_DEPTH = 0x004d87a4, OPEN_DIALOG = 0x004d87b4,
    ELEMENT_PARENT = 0x08, ELEMENT_CLASS = 0x18, ELEMENT_FLAGS = 0x20, LIST_FLAGS = 0x508,
    LIST = 5, LIST_ITEM = 0x0c, NUMBER_FIELD = 6, NOT_FOCUSABLE = 4, PLAIN_TEXT_LIST = 0x100000 };
enum { KEY_TAB = 0x09, KEY_LEFT = 0x25, KEY_UP, KEY_RIGHT, KEY_DOWN, KEY_ADD = 0x6b, KEY_SUBTRACT = 0x6d };

static uint32_t direction_key(uc_engine *uc, uint32_t buttons)
{
    const uint32_t key = buttons & SCE_CTRL_UP ? KEY_UP : buttons & SCE_CTRL_DOWN ? KEY_DOWN
        : buttons & SCE_CTRL_LEFT ? KEY_LEFT : KEY_RIGHT;
    const uint32_t focus = guest_word(uc, FOCUSED_ELEMENT);
    if (!focus) return key;
    const uint32_t kind = guest_word(uc, focus + ELEMENT_CLASS);
    // The arrow keys do not lead away from a label (0x416aba), only Tab does.
    if ((kind & LIST_ITEM) != LIST_ITEM && (guest_word(uc, focus + ELEMENT_FLAGS) & NOT_FOCUSABLE)) return KEY_TAB;
    // A list holds more items than it shows: the step to a hidden one ends on the list itself, which keeps up and down for its own
    // selection. Left and right lead on.
    if (kind == LIST) return key == KEY_UP || key == KEY_LEFT ? KEY_LEFT : KEY_RIGHT;
    if (kind == NUMBER_FIELD && key == KEY_LEFT) return KEY_SUBTRACT;
    if (kind == NUMBER_FIELD && key == KEY_RIGHT) return KEY_ADD;
    return key;
}

// 10.26 (points 17 and 26). The PC game moves the focus of its 2D menu with the arrow keys of WM_KEYDOWN (0x416a40), puts the pointer on
// the new element and takes Enter as a click there. Until 10.25 the port never sent them: the D-pad pushed the pointer, often into a gap
// where Enter hits nothing, and the stick took the joystick path (0x416bd0). That one loses up and left between two pictures and can
// leave the mouse capture on the old element, which then swallows the first Enter. Now both send the arrow key. Down and up need a
// picture between them: choosing a list item drops the focus (0x417cca) until the pointer gives it back.
static Win32WindowCallback menu_message(uc_engine *uc, Win32Window *window)
{
    if (window->menu_key) {
        window->text_value = window->menu_step = window->menu_key;
        window->menu_key = 0;
        return WIN32_WINDOW_KEY_UP_CALLBACK;
    }
    const uint64_t now = sceKernelGetProcessTimeWide();
    uint32_t held, pressed, scripted;
    pressed = win32_input_menu_directions(&held);
    if (race_drive_menu_cursor_buttons(&scripted)) {
        pressed = scripted & ~window->menu_scripted;
        held = window->menu_scripted = scripted;
    }
    pressed &= MENU_DIRECTIONS;
    held &= MENU_DIRECTIONS;
    const bool gui = race_drive_menu_gui(uc);
    if (gui != window->menu_gui) {
        window->menu_gui = gui;
        window->menu_dialog = false;
        window->menu_step = pressed = 0;
        window->menu_repeat = now + MENU_REPEAT_DELAY;
        // The 3D menus still run the joystick path and can leave a capture behind.
        const uint32_t nothing = 0;
        if (gui) uc_mem_write(uc, MOUSE_CAPTURE, &nothing, sizeof(nothing));
    }
    if (!gui) return WIN32_WINDOW_NO_CALLBACK;
    const uint32_t step = window->menu_step;
    window->menu_step = 0;
    race_drive_report_menu(uc, step);
    const bool dialog = guest_word(uc, OPEN_DIALOG) != 0;
    const uint32_t page = guest_word(uc, PAGE_STACK + guest_word(uc, PAGE_DEPTH) * sizeof(page));
    if (!dialog) {
        if (window->menu_dialog && page == window->menu_page) {
            // The dialog left the pointer where its button was and nothing has the focus: back to the element chosen before it.
            window->cursor_x = window->menu_x;
            window->cursor_y = window->menu_y;
        }
        window->menu_page = page;
        window->menu_x = window->cursor_x;
        window->menu_y = window->cursor_y;
    }
    window->menu_dialog = dialog;
    if (now < window->parked_until || guest_word(uc, TEXT_ACTIVE)) return WIN32_WINDOW_NO_CALLBACK;
    const uint32_t focus = step ? guest_word(uc, FOCUSED_ELEMENT) : 0;
    if (focus && window->menu_skipped < MENU_SKIP_LIMIT && (guest_word(uc, focus + ELEMENT_CLASS) & LIST_ITEM) == LIST_ITEM
        && (guest_word(uc, guest_word(uc, focus + ELEMENT_PARENT) + LIST_FLAGS) & PLAIN_TEXT_LIST)) {
        // The lines of a dialog's question take the focus like list items, but there is nothing to choose: one step further.
        ++window->menu_skipped;
        window->menu_key = step;
    } else {
        window->menu_skipped = 0;
        if (pressed) {
            window->menu_repeat = now + MENU_REPEAT_DELAY;
        } else if (held && now >= window->menu_repeat) {
            pressed = held;
            window->menu_repeat = now + MENU_REPEAT_INTERVAL;
        }
        if (!pressed) return WIN32_WINDOW_NO_CALLBACK;
        window->menu_key = direction_key(uc, pressed);
    }
    window->text_value = window->menu_key;
    return WIN32_WINDOW_KEY_DOWN_CALLBACK;
}
#endif

bool win32_window_call(uc_engine *uc, Win32Window *window, Win32WindowCall call,
    const uint32_t *args, uint32_t *result, Win32WindowCallback *callback)
{
    *result = 0;
    *callback = WIN32_WINDOW_NO_CALLBACK;
    switch (call) {
    case WIN32_WINDOW_GET_KEY_NAME:
        *result = key_name(uc, args);
        break;
    case WIN32_WINDOW_PEEK_MESSAGE:
        // Window creation dispatches messages synchronously and DirectInput supplies input separately.
#if VITA_GOG_RACE_PLAY
        switch (text_entry_poll(uc, &window->text_value)) {
        case TEXT_ENTRY_KEY: *callback = WIN32_WINDOW_KEY_CALLBACK; break;
        case TEXT_ENTRY_RELEASE: *callback = WIN32_WINDOW_TEXT_CALLBACK; break;
        case TEXT_ENTRY_DONE:
            // The game has put the pointer on OK (or back on Create Racer) while the field was still active. It gives the focus only to
            // an element the pointer enters (0x4154d3), so the cross button still went to the text field and opened the keyboard
            // again. A moment in the corner makes it enter the button once more.
            window->parked_until = sceKernelGetProcessTimeWide() + 400000;
            break;
        case TEXT_ENTRY_NOTHING: *callback = menu_message(uc, window); break;
        }
#endif
        break;
    case WIN32_WINDOW_GET_CURSOR_POS: {
        bool quit_probe = window->quit_menu_probe;
#if VITA_GOG_RACE_PLAY
        if (race_drive_menu_dpad_cursor()) {
            move_menu_cursor(window);
        } else {
            // 10.26: nobody moves the pointer by hand any more, so its picture goes. The same function (0x4082e0) asks for the picture
            // and for the mouse state; its two locals start at args[0], the return address follows. Without a position the game
            // leaves the picture out.
            enum { POINTER_PICTURE_RETURN = 0x40823f };
            if (guest_word(uc, args[0] + 2 * sizeof(uint32_t)) == POINTER_PICTURE_RETURN) break;
        }
        quit_probe = quit_probe || race_drive_postrace_exit_ready();
#else
        move_menu_cursor(window);
#endif
        if (quit_probe) {
            uint32_t dialog = 0;
            if (uc_mem_read(uc, 0x004d5570, &dialog, sizeof(dialog)) == UC_ERR_OK) {
                window->cursor_x = dialog == 0x10 ? 220 : 80;
                window->cursor_y = dialog == 0x10 ? 296 : 400;
            }
        }
        const bool parked = sceKernelGetProcessTimeWide() < window->parked_until;
        const int32_t point[] = {parked ? 1 : window->cursor_x, parked ? 1 : window->cursor_y};
        *result = args[0] != 0 && uc_mem_write(uc, args[0], point, sizeof(point)) == UC_ERR_OK;
        break;
    }
    case WIN32_WINDOW_SET_CURSOR_POS:
        window->cursor_x = (int32_t)args[0];
        window->cursor_y = (int32_t)args[1];
        *result = 1;
        break;
    case WIN32_WINDOW_MAP_VIRTUAL_KEY:
        // Only the sliders ask (0x41a640), for the keys with the scan codes of minus and equals.
        *result = args[1] != 1 ? 0 : args[0] == 0x0c ? 0xbd : args[0] == 0x0d ? 0xbb : 0;
        break;
    case WIN32_WINDOW_LOAD_ICON:
        // The guest can fall back to the system application icon.
        *result = args[0] == 0 && args[1] == DEFAULT_RESOURCE_ID ? ICON_HANDLE : 0;
        break;
    case WIN32_WINDOW_LOAD_CURSOR:
        *result = args[0] == 0 && args[1] == DEFAULT_RESOURCE_ID ? CURSOR_HANDLE : 0;
        break;
    case WIN32_WINDOW_GET_STOCK_OBJECT:
        *result = args[0] == BLACK_BRUSH ? BRUSH_HANDLE : 0;
        break;
    case WIN32_WINDOW_CREATE_FONT:
        *result = create_font(uc, window, args);
        break;
    case WIN32_WINDOW_DELETE_OBJECT:
        if (args[0] >= FONT_HANDLE_BASE && args[0] - FONT_HANDLE_BASE < WIN32_FONT_COUNT
            && window->fonts[args[0] - FONT_HANDLE_BASE].used) {
            window->fonts[args[0] - FONT_HANDLE_BASE] = (Win32Font){0};
            *result = 1;
        }
        break;
    case WIN32_WINDOW_REGISTER_CLASS:
        *result = register_class(uc, window, args[0]);
        break;
    case WIN32_WINDOW_FIND: {
        char title[sizeof(window->title)];
        if (window->handle != 0 && (args[0] == 0 || matches_class(uc, window, args[0]))
            && (args[1] == 0 || (read_string(uc, args[1], title, sizeof(title))
                && strings_equal_ignore_case(title, window->title)))) {
            *result = window->handle;
        }
        break;
    }
    case WIN32_WINDOW_GET_SYSTEM_METRICS:
        *result = system_metric(args[0]);
        break;
    case WIN32_WINDOW_CREATE:
        *result = create_window(uc, window, args);
        if (*result != 0) {
            *callback = WIN32_WINDOW_CREATE_CALLBACK;
        }
        break;
    case WIN32_WINDOW_SHOW:
        if (window->handle != 0 && args[0] == window->handle) {
            bool visible = args[1] != 0;
            *result = window->visible;
            if (visible != window->visible) {
                window->visible = visible;
                *callback = WIN32_WINDOW_SHOW_CALLBACK;
            }
        }
        break;
    case WIN32_WINDOW_UPDATE:
        if (window->handle != 0 && args[0] == window->handle) {
            *result = 1;
            if (window->visible && window->needs_paint) {
                *callback = WIN32_WINDOW_PAINT_CALLBACK;
            }
        }
        break;
    case WIN32_WINDOW_DEFAULT_PROC:
        if (window->handle != 0 && args[0] == window->handle) {
            *result = args[1] == WIN32_WM_NCCREATE || args[1] == WM_ERASEBKGND;
            if (args[1] == WIN32_WM_PAINT) {
                window->needs_paint = false;
            }
        }
        break;
    case WIN32_WINDOW_INIT_COMMON_CONTROLS:
        // The ABI has no result and the current path uses an application-owned class.
        break;
    case WIN32_WINDOW_SET_POS:
        if (window->handle != 0 && args[0] == window->handle) {
            if ((args[6] & SWP_NOMOVE) == 0) {
                window->x = (int32_t)args[2];
                window->y = (int32_t)args[3];
            }
            if ((args[6] & SWP_NOSIZE) == 0) {
                if (args[4] > INT32_MAX || args[5] > INT32_MAX) {
                    return false;
                }
                window->width = (int32_t)args[4];
                window->height = (int32_t)args[5];
                window->needs_paint = true;
            }
            *result = 1;
        }
        break;
    default:
        return false;
    }
    return true;
}
