#ifndef VITA_WIN32_INPUT_H
#define VITA_WIN32_INPUT_H

#include "win32_callback.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>
#if VITA_GOG_RACE_PLAY
#include <psp2/ctrl.h>
#endif

// Buttons the scripted test drives press for thrust and brake in the race (keyboard_bindings).
#define VITA_PAD_THRUST SCE_CTRL_RTRIGGER
#define VITA_PAD_BRAKE SCE_CTRL_LTRIGGER

enum {
    WIN32_INPUT_THUNK_BASE = 0x50003000,
    WIN32_INPUT_THUNK_STRIDE = 8,
    WIN32_INPUT_METHOD_SLOTS = 32,
    WIN32_INPUT_ROOT = 0, WIN32_INPUT_KEYBOARD, WIN32_INPUT_JOYSTICK, WIN32_INPUT_INTERFACE_COUNT,
    WIN32_INPUT_KEYS = 256,
    WIN32_INPUT_EVENTS = 64,
};

typedef struct {
    uint32_t offset, value, timestamp, sequence;
} Win32InputEvent;

typedef struct {
    uint32_t input_refs, keyboard_refs, window;
    uint32_t joystick_refs, joystick_window;
    uint32_t sequence;
    unsigned queue_start, queue_count, queue_limit;
    bool acquired, formatted, overflow;
    bool joystick_acquired, joystick_formatted;
    uint8_t keys[WIN32_INPUT_KEYS];
    uint8_t offsets[WIN32_INPUT_KEYS];
    bool mapped[WIN32_INPUT_KEYS];
    Win32InputEvent queue[WIN32_INPUT_EVENTS];
    unsigned state_reads, event_reads, delivered_events;
    unsigned joystick_reads;
    int32_t joystick_x_min, joystick_x_max;
#if VITA_GOG_RACE_PLAY
    bool race_active, catalog_probe_pad;
    bool menu_gui; // 10.26: the 2D menu gets directions as arrow keys (win32_window.c); the stick axes stay at rest
    uint8_t catalog_probe_lx;
    unsigned stick_pushes; // 11.39: pushes of the stick a 3D menu got after they were over (win32_input.c, stick_push)
    uint32_t menu_probe_buttons; // 09.24: buttons a menu diagnosis presses, without the driving state of drive_override
#endif
#if VITA_GOG_AUTO_MENU_TEST
    uint64_t menu_test_started;
    bool menu_test_hold, menu_script_active;
    uint32_t menu_script_buttons;
    uint8_t menu_script_lx;
#endif
#if VITA_GOG_RACE_DRIVE
    bool drive_override;
    uint32_t drive_buttons;
    uint8_t drive_lx;
#endif
} Win32Input;

bool win32_input_setup(uc_engine *uc);
uint32_t win32_input_create(uc_engine *uc, Win32Input *input, const uint32_t *args);
const char *win32_input_interface_name(unsigned interface);
const char *win32_input_method_name(unsigned interface, unsigned slot);
unsigned win32_input_method_args(unsigned interface, unsigned slot);
uint32_t win32_input_call(uc_engine *uc, Win32Input *input, unsigned interface, unsigned slot,
    const uint32_t *args, Win32GuestCallback *callback);

#if VITA_GOG_RACE_PLAY
int win32_input_capture_start(void);
void win32_input_after_finish(bool after_finish);  // the cross button is the throttle as well
void win32_input_capture(const SceCtrlData *pad);
void win32_input_capture_stop(void);
void win32_input_drop_presses(Win32Input *input);
void win32_input_menu_shown(Win32Input *input, FILE *log);  // the first picture of the menu: from now on its buttons count
bool win32_input_keeps_stick(void);  // false: marker menu-stick-live
uint32_t win32_input_menu_directions(uint32_t *held);  // D-pad buttons, also for the stick; the result: pressed since the last call
#endif

#endif
