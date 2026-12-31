#include "win32_input.h"
#if VITA_GOG_RACE_PLAY
#include "race_drive.h"
#include "race_tick.h"
#include "text_entry.h"
#endif

#include <psp2/ctrl.h>
#if VITA_GOG_RACE_PLAY
#include <psp2/io/fcntl.h>
#endif
#include <psp2/kernel/processmgr.h>
#if VITA_GOG_RACE_PLAY
#include <psp2/kernel/threadmgr.h>
#endif
#include <inttypes.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum {
    INPUT_PAGE = 0x33200000,
    KEYBOARD_INSTANCE = INPUT_PAGE + 0x300,
    KEYBOARD_TYPE = 3,
    JOYSTICK_TYPE = 4,
    DEVICE_ATTACHED = 1,
    KEYBOARD_BUTTON_OBJECT = 0x0c,
    BUFFER_SIZE_PROPERTY = 1,
    RANGE_PROPERTY = 4,
    PROPERTY_BY_OFFSET = 1,
    ABSOLUTE_AXES = 1,
    AXIS_OBJECT = 3,
    JOYSTICK_MIN = -32768, JOYSTICK_MAX = 32767,
    DATA_PEEK = 1,
    PAD_SCRIPTED = 2,
};

static const uint32_t invalid_argument = UINT32_C(0x80070057);
static const uint32_t no_interface = UINT32_C(0x80004002);
static const uint32_t object_not_found = UINT32_C(0x80070002);
static const uint32_t not_acquired = UINT32_C(0x8007000c);
static const uint32_t not_buffered = UINT32_C(0x80040207);
static const uint8_t keyboard_guid[] = {0x61, 0x2b, 0x1d, 0x6f, 0xa0, 0xd5, 0xcf, 0x11,
    0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0, 0};
static const uint8_t unknown_iid[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};
static const uint8_t joystick_guid[] = {0x09, 0xe8, 0x70, 0x83, 0xbb, 0xbb, 0x68, 0x4e,
    0x99, 0xf0, 0x37, 0x84, 0xd9, 0xb6, 0x5a, 0xa5};
static const uint8_t input_iid[] = {0x60, 0x13, 0x52, 0x89, 0x8a, 0xaa, 0xcf, 0x11,
    0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0, 0};
static const uint8_t device_iid[] = {0x80, 0xe6, 0x44, 0x59, 0x2e, 0xc9, 0xcf, 0x11,
    0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0, 0};
static const uint8_t device2_iid[] = {0x82, 0xe6, 0x44, 0x59, 0x2e, 0xc9, 0xcf, 0x11,
    0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0, 0};

typedef struct {
    uint32_t size;
    uint8_t instance[16], product[16];
    uint32_t type;
    char instance_name[260], product_name[260];
    uint8_t force_feedback[16];
    uint16_t usage_page, usage;
} InputDeviceInstance;

typedef struct {
    int32_t axes[6], sliders[2];
    uint32_t pov[4];
    uint8_t buttons[32];
} JoystickState;

_Static_assert(sizeof(InputDeviceInstance) == 580, "DIDEVICEINSTANCEA guest layout");
_Static_assert(sizeof(JoystickState) == 80, "DIJOYSTATE guest layout");

static const struct {
    const char *name;
    unsigned args;
} methods[WIN32_INPUT_INTERFACE_COUNT][WIN32_INPUT_METHOD_SLOTS] = {
    {
        [0] = {"QueryInterface", 3}, [1] = {"AddRef", 1}, [2] = {"Release", 1},
        [3] = {"CreateDevice", 4}, [4] = {"EnumDevices", 5},
    },
    {
        [0] = {"QueryInterface", 3}, [1] = {"AddRef", 1}, [2] = {"Release", 1},
        [3] = {"GetCapabilities", 2}, [6] = {"SetProperty", 3}, [7] = {"Acquire", 1},
        [8] = {"Unacquire", 1}, [9] = {"GetDeviceState", 3}, [10] = {"GetDeviceData", 5},
        [11] = {"SetDataFormat", 2}, [13] = {"SetCooperativeLevel", 3},
    },
    {
        [0] = {"QueryInterface", 3}, [1] = {"AddRef", 1}, [2] = {"Release", 1},
        [3] = {"GetCapabilities", 2}, [5] = {"GetProperty", 3}, [7] = {"Acquire", 1},
        [8] = {"Unacquire", 1}, [9] = {"GetDeviceState", 3}, [11] = {"SetDataFormat", 2},
        [13] = {"SetCooperativeLevel", 3}, [25] = {"Poll", 1},
    },
};

static uint32_t object_address(unsigned interface)
{
    return INPUT_PAGE + interface * sizeof(uint32_t);
}

static bool write_u32(uc_engine *uc, uint32_t address, uint32_t value)
{
    return address != 0 && uc_mem_write(uc, address, &value, sizeof(value)) == UC_ERR_OK;
}

const char *win32_input_interface_name(unsigned interface)
{
    static const char *const names[] = {"IDirectInputA", "IDirectInputDeviceA", "IDirectInputDevice2A"};
    return names[interface];
}

const char *win32_input_method_name(unsigned interface, unsigned slot)
{
    return methods[interface][slot].name;
}

unsigned win32_input_method_args(unsigned interface, unsigned slot)
{
    return methods[interface][slot].args;
}

bool win32_input_setup(uc_engine *uc)
{
    static uint8_t page[4096] __attribute__((aligned(4096)));
#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
    race_tick_method_page(INPUT_PAGE, page);  // 11.43: the translations read the object and its method table at every call
#endif
    if (uc_mem_map_ptr(uc, INPUT_PAGE, sizeof(page), UC_PROT_READ | UC_PROT_WRITE, page) != UC_ERR_OK
        || uc_mem_map(uc, WIN32_INPUT_THUNK_BASE, 4096, UC_PROT_READ | UC_PROT_EXEC) != UC_ERR_OK) {
        return false;
    }
    for (unsigned interface = 0; interface < WIN32_INPUT_INTERFACE_COUNT; ++interface) {
        uint32_t vtable[WIN32_INPUT_METHOD_SLOTS];
        uint32_t table = INPUT_PAGE + 0x40 + interface * sizeof(vtable);
        for (unsigned i = 0; i < WIN32_INPUT_METHOD_SLOTS; ++i) {
            uint32_t index = interface * WIN32_INPUT_METHOD_SLOTS + i;
            vtable[i] = WIN32_INPUT_THUNK_BASE + index * WIN32_INPUT_THUNK_STRIDE;
            unsigned args = methods[interface][i].args;
            const uint8_t stub[] = {args == 0 ? 0xf4 : 0xc2, (uint8_t)(args * 4), 0};
            if (uc_mem_write(uc, vtable[i], stub, sizeof(stub)) != UC_ERR_OK) {
                return false;
            }
        }
        if (uc_mem_write(uc, table, vtable, sizeof(vtable)) != UC_ERR_OK
            || !write_u32(uc, object_address(interface), table)) {
            return false;
        }
    }
    return true;
}

uint32_t win32_input_create(uc_engine *uc, Win32Input *input, const uint32_t *args)
{
    if (args[0] == 0 || args[1] < 0x300 || args[1] > 0x700 || args[3] != 0
        || !write_u32(uc, args[2], object_address(0))) {
        return invalid_argument;
    }
    ++input->input_refs;
    return 0;
}

static uint32_t enumerate_devices(uc_engine *uc, const uint32_t *args, Win32GuestCallback *callback)
{
    if (args[2] == 0) {
        return invalid_argument;
    }
    if (args[4] & 0x100) {
        return 0;
    }
    InputDeviceInstance devices[2];
    unsigned count = 0;
    if (args[1] == 0 || args[1] == KEYBOARD_TYPE) {
        devices[count] = (InputDeviceInstance){.size = sizeof(devices[0]), .type = KEYBOARD_TYPE,
            .instance_name = "PS Vita buttons", .product_name = "PS Vita buttons", .usage_page = 1, .usage = 6};
        memcpy(devices[count].instance, keyboard_guid, sizeof(keyboard_guid));
        memcpy(devices[count].product, keyboard_guid, sizeof(keyboard_guid));
        ++count;
    }
    if (args[1] == 0 || args[1] == JOYSTICK_TYPE) {
        devices[count] = (InputDeviceInstance){.size = sizeof(devices[0]), .type = JOYSTICK_TYPE,
            .instance_name = "PS Vita analog stick", .product_name = "PS Vita analog stick", .usage_page = 1, .usage = 4};
        memcpy(devices[count].instance, joystick_guid, sizeof(joystick_guid));
        memcpy(devices[count].product, joystick_guid, sizeof(joystick_guid));
        ++count;
    }
    if (count == 0) {
        return 0;
    }
    if (uc_mem_write(uc, KEYBOARD_INSTANCE, devices, count * sizeof(devices[0])) != UC_ERR_OK) {
        return invalid_argument;
    }
    *callback = (Win32GuestCallback){.address = args[2], .count = 2, .args = {KEYBOARD_INSTANCE, args[3]},
        .repeats = count, .first_arg_stride = sizeof(devices[0])};
    return 0;
}

static uint32_t keyboard_format(uc_engine *uc, Win32Input *input, uint32_t address)
{
    uint32_t format[6];
    uint32_t objects[WIN32_INPUT_KEYS][4];
    if (input->acquired || address == 0 || uc_mem_read(uc, address, format, sizeof(format)) != UC_ERR_OK
        || format[0] != sizeof(format) || format[1] != sizeof(objects[0]) || format[3] != WIN32_INPUT_KEYS
        || format[4] > WIN32_INPUT_KEYS || format[5] == 0
        || uc_mem_read(uc, format[5], objects, format[4] * sizeof(objects[0])) != UC_ERR_OK) {
        return invalid_argument;
    }
    uint8_t offsets[WIN32_INPUT_KEYS] = {0};
    bool mapped[WIN32_INPUT_KEYS] = {0};
    for (unsigned i = 0; i < format[4]; ++i) {
        uint32_t code = (objects[i][2] >> 8) & 0xffff;
        if (objects[i][1] >= WIN32_INPUT_KEYS || code >= WIN32_INPUT_KEYS
            || (objects[i][2] & KEYBOARD_BUTTON_OBJECT) == 0 || mapped[code]) {
            return invalid_argument;
        }
        offsets[code] = (uint8_t)objects[i][1];
        mapped[code] = true;
    }
    memcpy(input->offsets, offsets, sizeof(offsets));
    memcpy(input->mapped, mapped, sizeof(mapped));
    input->formatted = true;
    return 0;
}

// Right stick directions as extra bits; no Vita button uses them.
enum { RIGHT_STICK_LEFT = 1u << 30, RIGHT_STICK_RIGHT = 1u << 31 };

// Vita layout (user's choice, 08.42). The functions come from the game's control map;
// win32_files.c binds Enter to boost there, so Cross still confirms in menus.
static const struct {
    uint32_t buttons;
    uint8_t key;
} keyboard_bindings[] = {
    {SCE_CTRL_CIRCLE | SCE_CTRL_START, 0x01}, // Escape: pause, back
    {SCE_CTRL_SELECT, 0x1d}, // Left Ctrl: camera
    {SCE_CTRL_TRIANGLE, 0x13}, // R: repair
    {SCE_CTRL_CROSS, 0x1c}, // Enter: confirm, boost in the race
    {SCE_CTRL_SQUARE, 0x39}, // Space: slide
    {SCE_CTRL_RTRIGGER, 0x11}, // W: thrust
    {SCE_CTRL_LTRIGGER, 0x1f}, // S: brake
    {RIGHT_STICK_LEFT, 0x1e}, // A: roll left
    {RIGHT_STICK_RIGHT, 0x20}, // D: roll right
    {SCE_CTRL_UP, 0xc8},
    {SCE_CTRL_LEFT, 0xcb},
    {SCE_CTRL_RIGHT, 0xcd},
    {SCE_CTRL_DOWN, 0xd0},
};

static const uint32_t keyboard_buttons = SCE_CTRL_CIRCLE | SCE_CTRL_START | SCE_CTRL_SELECT
    | SCE_CTRL_TRIANGLE | SCE_CTRL_CROSS | SCE_CTRL_SQUARE | SCE_CTRL_RTRIGGER | SCE_CTRL_LTRIGGER
    | SCE_CTRL_UP | SCE_CTRL_LEFT | SCE_CTRL_RIGHT | SCE_CTRL_DOWN;

typedef struct {
    uint32_t buttons, stick_keys, timestamp;
} KeyboardSample;

static KeyboardSample keyboard_sample(const SceCtrlData *pad)
{
    return (KeyboardSample){
        .buttons = (pad->buttons & keyboard_buttons)
            | (pad->rx < 76 ? RIGHT_STICK_LEFT : 0) | (pad->rx > 180 ? RIGHT_STICK_RIGHT : 0),
        .stick_keys = (pad->lx < 76 ? SCE_CTRL_LEFT : 0) | (pad->lx > 180 ? SCE_CTRL_RIGHT : 0)
            | (pad->ly < 76 ? SCE_CTRL_UP : 0) | (pad->ly > 180 ? SCE_CTRL_DOWN : 0),
    };
}

#if VITA_GOG_RACE_PLAY
static SceUID capture_mutex = -1;
static KeyboardSample capture_latest, capture_queue[WIN32_INPUT_EVENTS];
static unsigned capture_start, capture_count;
static bool capture_ready, capture_overflow;
static bool stick_live_only;  // marker menu-stick-live, see stick_push

// 11.88: until the game shows the first picture of its menu, no button reaches it. Until then a press belongs to the start films or to the
// screen of the loading; the menu took it with its first picture and opened the player list. A button that is still down then counts again
// once it has been released. Films beside the loading, after it or none: the first picture comes after all of that. Scripted pads of tests
// do not pass here, and the films read the pad themselves (movie_player.c). Marker start-buttons-old: as until 11.87.
static atomic_bool menu_shown;
static atomic_uint down_at_menu;  // buttons down at the first picture and not released since

static void hold_back_buttons(SceCtrlData *pad)
{
    if (!atomic_load_explicit(&menu_shown, memory_order_acquire)) {
        pad->buttons = 0;
    } else if (atomic_load_explicit(&down_at_menu, memory_order_relaxed)) {
        const uint32_t still = atomic_fetch_and_explicit(&down_at_menu, pad->buttons, memory_order_relaxed) & pad->buttons;
        pad->buttons &= ~still;
    }
}

int win32_input_capture_start(void)
{
    if (sceIoRemove("ux0:/data/SW_RACER/start-buttons-old.txt") >= 0) atomic_store_explicit(&menu_shown, true, memory_order_release);
    stick_live_only = sceIoRemove("ux0:/data/SW_RACER/menu-stick-live.txt") >= 0;
    capture_mutex = sceKernelCreateMutex("RacerKeyboard", 0, 0, NULL);
    return capture_mutex < 0 ? capture_mutex : 0;
}

void win32_input_capture_stop(void)
{
    if (capture_mutex >= 0) {
        sceKernelDeleteMutex(capture_mutex);
    }
}

// Behind the finish the game waits for the throttle. The cross button confirms everywhere else, so there too (point 16, 09.98).
static atomic_bool cross_is_throttle;

void win32_input_after_finish(bool after_finish)
{
    atomic_store_explicit(&cross_is_throttle, after_finish, memory_order_relaxed);
}

static void adjust_pad(SceCtrlData *pad)
{
    hold_back_buttons(pad);
    text_entry_filter_pad(pad);
    if ((pad->buttons & SCE_CTRL_CROSS) && atomic_load_explicit(&cross_is_throttle, memory_order_relaxed))
        pad->buttons |= VITA_PAD_THRUST;
}

// 10.26: directions for the 2D menu, D-pad and left stick alike. The sampler sees every press, however long a picture takes.
static atomic_uint menu_held, menu_pressed;

static void note_menu_directions(const SceCtrlData *pad)
{
    enum { DPAD = SCE_CTRL_UP | SCE_CTRL_RIGHT | SCE_CTRL_DOWN | SCE_CTRL_LEFT, STICK_PRESS = 64, STICK_RELEASE = 40 };
    static uint32_t stick; // One direction until the stick is back near its rest position.
    const int x = pad->lx - 128, y = pad->ly - 128, limit = stick ? STICK_RELEASE : STICK_PRESS;
    if (abs(x) < limit && abs(y) < limit) {
        stick = 0;
    } else if (!stick) {
        stick = abs(x) > abs(y) ? (x < 0 ? SCE_CTRL_LEFT : SCE_CTRL_RIGHT) : (y < 0 ? SCE_CTRL_UP : SCE_CTRL_DOWN);
    }
    const uint32_t now = (pad->buttons & DPAD) | stick;
    const uint32_t before = atomic_exchange_explicit(&menu_held, now, memory_order_relaxed);
    atomic_fetch_or_explicit(&menu_pressed, now & ~before, memory_order_relaxed);
}

uint32_t win32_input_menu_directions(uint32_t *held)
{
    *held = atomic_load_explicit(&menu_held, memory_order_relaxed);
    return atomic_exchange_explicit(&menu_pressed, 0, memory_order_relaxed);
}

// 11.39 (Punkt 27): the 3D menus read the stick live once per picture, so a push that begins and ends between two pictures (40 to 50 ms
// on Buy Parts and Upgrades) was lost. The sampler (every 8 ms) keeps the strongest deflection of a push until read_joystick has
// delivered it once. What the game has read live is not delivered again after the release, so a push stays one step. A push from
// before a longer gap (a new screen loads) is dropped. Only in the 3D menus (stick_push_allowed). Marker menu-stick-live: only the live
// stick, as until 11.38. Under capture_mutex.
enum { STICK_PUSH = 64, STICK_REST = 40, STICK_FULL = 104 };  // of 128; the game's thresholds are 0.5 (0x485840) and 0.8 (0x405bec)
enum { STICK_KEEP_US = 300000 };
static struct {
    bool pushed, pending;     // the stick is away from its rest position; its deflection has not been delivered yet
    uint8_t lx, ly;           // the strongest deflection of this push
    int strength, delivered;  // of this push: the strongest sample, the strongest the game has read
    uint64_t at_us;           // time of the strongest sample
} stick_push;

static int stick_strength(const SceCtrlData *pad)
{
    const int x = abs(pad->lx - 128), y = abs(pad->ly - 128);
    return x > y ? x : y;
}

// Sampler thread, under capture_mutex.
static void note_stick_push(const SceCtrlData *pad)
{
    const int strength = stick_strength(pad);
    if (stick_push.pushed && strength < STICK_REST) stick_push.pushed = false;
    if (!stick_push.pushed) {
        if (strength < STICK_PUSH) return;
        stick_push.pushed = true;
        stick_push.strength = stick_push.delivered = 0;
    }
    if (strength <= stick_push.strength) return;
    stick_push.strength = strength;
    stick_push.lx = pad->lx;
    stick_push.ly = pad->ly;
    stick_push.at_us = sceKernelGetProcessTimeWide();
    stick_push.pending = stick_push.delivered < STICK_FULL;
}

// Not in the race with its camera flight, countdown and the scene behind the finish, not in the 2D menu (arrow keys).
static bool stick_push_allowed(const Win32Input *input)
{
    return !stick_live_only && !input->menu_gui && !input->race_active && !race_drive_before_start()
        && !atomic_load_explicit(&cross_is_throttle, memory_order_relaxed);
}

// Each read of the joystick takes the kept push; where it is not allowed, it is gone.
static void take_stick_push(Win32Input *input, SceCtrlData *pad, bool allowed)
{
    if (capture_mutex < 0 || sceKernelLockMutex(capture_mutex, 1, NULL) < 0) {
        return;
    }
    int strength = stick_strength(pad);
    if (allowed && stick_push.pending && stick_push.strength > strength
        && sceKernelGetProcessTimeWide() - stick_push.at_us < STICK_KEEP_US) {
        if (strength < STICK_REST) ++input->stick_pushes;
        strength = stick_push.strength;
        pad->lx = stick_push.lx;
        pad->ly = stick_push.ly;
    }
    stick_push.pending = false;
    if (strength > stick_push.delivered) stick_push.delivered = strength;
    sceKernelUnlockMutex(capture_mutex, 1);
}

bool win32_input_keeps_stick(void)
{
    return !stick_live_only;
}

// 10.27: presses collected during a film belong to the film, not to the menu or race behind it.
static unsigned take_keyboard_samples(KeyboardSample *samples, bool *overflow);

void win32_input_drop_presses(Win32Input *input)
{
    uint32_t held;
    take_keyboard_samples(NULL, NULL);
    win32_input_menu_directions(&held);
    if (capture_mutex >= 0 && sceKernelLockMutex(capture_mutex, 1, NULL) >= 0) {
        stick_push.pending = false;
        sceKernelUnlockMutex(capture_mutex, 1);
    }
    input->queue_start = input->queue_count = 0;
}

void win32_input_menu_shown(Win32Input *input, FILE *log)
{
    if (atomic_load_explicit(&menu_shown, memory_order_relaxed)) {
        fputs("start_buttons=old\n", log);
        return;
    }
    SceCtrlData pad;
    const uint32_t down = sceCtrlPeekBufferPositive(0, &pad, 1) > 0 ? pad.buttons : 0;
    win32_input_drop_presses(input);  // pushes of the stick
    atomic_store_explicit(&down_at_menu, down, memory_order_relaxed);
    atomic_store_explicit(&menu_shown, true, memory_order_release);
    fprintf(log, "start_buttons=held_back down=%08" PRIx32 "\n", down);
}

void win32_input_capture(const SceCtrlData *raw)
{
    SceCtrlData pad = *raw;
    adjust_pad(&pad);
    note_menu_directions(&pad);
    const KeyboardSample sample = keyboard_sample(&pad);
    if (capture_mutex < 0 || sceKernelLockMutex(capture_mutex, 1, NULL) < 0) {
        return;
    }
    note_stick_push(&pad);
    if (!capture_ready || sample.buttons != capture_latest.buttons || sample.stick_keys != capture_latest.stick_keys) {
        capture_latest = sample;
        capture_latest.timestamp = (uint32_t)(sceKernelGetProcessTimeWide() / 1000);
        capture_ready = true;
        if (capture_count == WIN32_INPUT_EVENTS) {
            capture_start = (capture_start + 1) % WIN32_INPUT_EVENTS;
            --capture_count;
            capture_overflow = true;
        }
        capture_queue[(capture_start + capture_count++) % WIN32_INPUT_EVENTS] = capture_latest;
    }
    sceKernelUnlockMutex(capture_mutex, 1);
}

// Take transitions in order. A NULL output discards history across acquire and scripted input.
static unsigned take_keyboard_samples(KeyboardSample *samples, bool *overflow)
{
    if (capture_mutex < 0 || sceKernelLockMutex(capture_mutex, 1, NULL) < 0) {
        return 0;
    }
    unsigned count = 0;
    if (samples && capture_ready) {
        *overflow |= capture_overflow;
        for (unsigned i = 0; i < capture_count; ++i) {
            samples[count++] = capture_queue[(capture_start + i) % WIN32_INPUT_EVENTS];
        }
        if (count == 0) {
            samples[count++] = capture_latest;
            samples[0].timestamp = (uint32_t)(sceKernelGetProcessTimeWide() / 1000);
        }
    }
    capture_start = capture_count = 0;
    capture_overflow = false;
    sceKernelUnlockMutex(capture_mutex, 1);
    return count;
}
#endif

static int read_pad(Win32Input *input, SceCtrlData *pad)
{
#if VITA_GOG_RACE_PLAY
    if (input->catalog_probe_pad) {
        *pad = (SceCtrlData){.buttons = VITA_PAD_THRUST, .lx = input->catalog_probe_lx, .ly = 128, .rx = 128, .ry = 128};
        return PAD_SCRIPTED;
    }
    if (input->menu_probe_buttons) {
        *pad = (SceCtrlData){.buttons = input->menu_probe_buttons, .lx = 128, .ly = 128, .rx = 128, .ry = 128};
        return PAD_SCRIPTED;
    }
#endif
    const int sampled = sceCtrlPeekBufferPositive(0, pad, 1);
#if VITA_GOG_RACE_PLAY
    adjust_pad(pad);
#endif
#if VITA_GOG_RACE_DRIVE
    if (input->drive_override) {
        *pad = (SceCtrlData){.buttons = input->drive_buttons, .lx = input->drive_lx, .ly = 128, .rx = 128, .ry = 128};
        return PAD_SCRIPTED;
    }
#endif
#if VITA_GOG_AUTO_MENU_TEST
    if (input->menu_script_active) {
        *pad = (SceCtrlData){.buttons = input->menu_script_buttons, .lx = input->menu_script_lx, .ly = 128, .rx = 128, .ry = 128};
        return PAD_SCRIPTED;
    }
    if (input->menu_test_started && sampled > 0 && (pad->buttons & keyboard_buttons)) {
        input->menu_test_started = 0;
    }
    if (input->menu_test_started && !input->menu_test_hold) {
        const uint64_t elapsed = sceKernelGetProcessTimeWide() - input->menu_test_started;
        if (elapsed >= UINT64_C(200000000)) {
            input->menu_test_started = 0;
        } else if (elapsed >= UINT64_C(25000000)) {
            const bool confirm = (elapsed - UINT64_C(25000000)) % UINT64_C(7000000) < UINT64_C(3000000);
            *pad = (SceCtrlData){.buttons = confirm ? SCE_CTRL_CROSS : 0, .lx = 128, .ly = 128, .rx = 128, .ry = 128};
            return PAD_SCRIPTED;
        }
    }
#endif
    (void)input;
    return sampled;
}

static void apply_keyboard_sample(Win32Input *input, KeyboardSample sample)
{
    const uint32_t buttons = sample.buttons | (input->joystick_acquired ? 0 : sample.stick_keys);
    for (unsigned i = 0; i < sizeof(keyboard_bindings) / sizeof(keyboard_bindings[0]); ++i) {
        const uint8_t key = keyboard_bindings[i].key;
        const uint8_t value = (buttons & keyboard_bindings[i].buttons) ? 0x80 : 0;
        const bool changed = value != input->keys[key];
        input->keys[key] = value;
        if (!changed || !input->mapped[key] || input->queue_limit == 0) {
            continue;
        }
        if (input->queue_count == input->queue_limit) {
            input->queue_start = (input->queue_start + 1) % WIN32_INPUT_EVENTS;
            --input->queue_count;
            input->overflow = true;
        }
        unsigned end = (input->queue_start + input->queue_count++) % WIN32_INPUT_EVENTS;
        input->queue[end] = (Win32InputEvent){input->offsets[key], value, sample.timestamp, ++input->sequence};
    }
}

static void sample_keyboard(Win32Input *input)
{
    SceCtrlData pad = {0};
    const int sampled = read_pad(input, &pad);
#if VITA_GOG_RACE_PLAY
    if (sampled == PAD_SCRIPTED) {
        take_keyboard_samples(NULL, NULL);
    } else {
        KeyboardSample samples[WIN32_INPUT_EVENTS];
        const unsigned count = take_keyboard_samples(samples, &input->overflow);
        if (count != 0) {
            for (unsigned i = 0; i < count; ++i) {
                apply_keyboard_sample(input, samples[i]);
            }
            return;
        }
    }
#endif
    if (sampled > 0) {
        KeyboardSample sample = keyboard_sample(&pad);
        sample.timestamp = (uint32_t)(sceKernelGetProcessTimeWide() / 1000);
        apply_keyboard_sample(input, sample);
    }
}

static uint32_t keyboard_events(uc_engine *uc, Win32Input *input, const uint32_t *args)
{
    if (!input->acquired) {
        return not_acquired;
    }
    if (input->queue_limit == 0) {
        return not_buffered;
    }
    uint32_t count;
    if ((args[1] != sizeof(Win32InputEvent) && args[1] != 20) || (args[4] & ~DATA_PEEK)
        || args[3] == 0 || uc_mem_read(uc, args[3], &count, sizeof(count)) != UC_ERR_OK) {
        return invalid_argument;
    }
    sample_keyboard(input);
    ++input->event_reads;
    if (count > input->queue_count) {
        count = input->queue_count;
    }
#if VITA_GOG_RACE_PLAY
    if (!input->race_active && args[2] != 0) {
        bool seen[WIN32_INPUT_KEYS] = {0};
        for (unsigned i = 0; i < count; ++i) {
            const unsigned offset = input->queue[(input->queue_start + i) % WIN32_INPUT_EVENTS].offset;
            // The menu checks held state after the entire batch. Leave a release
            // and any following transitions for its next poll.
            if (seen[offset]) {
                count = i;
                break;
            }
            seen[offset] = true;
        }
    }
#endif
    if (args[2] != 0) {
        uint32_t data[WIN32_INPUT_EVENTS * 5] = {0};
        for (unsigned i = 0; i < count; ++i) {
            Win32InputEvent *event = &input->queue[(input->queue_start + i) % WIN32_INPUT_EVENTS];
            memcpy((uint8_t *)data + i * args[1], event, sizeof(*event));
        }
        if (uc_mem_write(uc, args[2], data, count * args[1]) != UC_ERR_OK) {
            return invalid_argument;
        }
    }
    if (!write_u32(uc, args[3], count)) {
        return invalid_argument;
    }
    uint32_t result = input->overflow ? 1 : 0;
    if (!(args[4] & DATA_PEEK)) {
        input->queue_start = (input->queue_start + count) % WIN32_INPUT_EVENTS;
        input->queue_count -= count;
        input->overflow = false;
        input->delivered_events += count;
    }
    return result;
}

static uint32_t call_keyboard(uc_engine *uc, Win32Input *input, unsigned slot, const uint32_t *args)
{
    switch (slot) {
    case 3: {
        uint32_t size;
        uint32_t caps[11] = {[0] = sizeof(caps), [1] = DEVICE_ATTACHED, [2] = KEYBOARD_TYPE, [4] = 128};
        if (args[1] == 0 || uc_mem_read(uc, args[1], &size, sizeof(size)) != UC_ERR_OK
            || (size != sizeof(caps) && size != 24)) {
            return invalid_argument;
        }
        caps[0] = size;
        return uc_mem_write(uc, args[1], caps, size) == UC_ERR_OK ? 0 : invalid_argument;
    }
    case 6: {
        uint32_t property[5];
        if (input->acquired || args[1] != BUFFER_SIZE_PROPERTY || args[2] == 0
            || uc_mem_read(uc, args[2], property, sizeof(property)) != UC_ERR_OK
            || property[0] != sizeof(property) || property[1] != 16 || property[3] != 0) {
            return invalid_argument;
        }
        input->queue_limit = property[4] <= WIN32_INPUT_EVENTS ? property[4] : WIN32_INPUT_EVENTS;
        return 0;
    }
    case 7:
        if (!input->formatted || input->window == 0) {
            return invalid_argument;
        }
        if (input->acquired) {
            return 1;
        }
        sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
#if VITA_GOG_RACE_PLAY
        take_keyboard_samples(NULL, NULL);
#endif
        input->acquired = true;
        return 0;
    case 8:
        input->acquired = false;
        input->queue_start = 0;
        input->queue_count = 0;
        input->overflow = false;
        memset(input->keys, 0, sizeof(input->keys));
        return 0;
    case 9: {
        if (!input->acquired) {
            return not_acquired;
        }
        if (args[1] != WIN32_INPUT_KEYS || args[2] == 0) {
            return invalid_argument;
        }
        uint8_t state[WIN32_INPUT_KEYS] = {0};
        sample_keyboard(input);
        ++input->state_reads;
        for (unsigned i = 0; i < WIN32_INPUT_KEYS; ++i) {
            if (input->mapped[i]) {
                state[input->offsets[i]] = input->keys[i];
            }
        }
        return uc_mem_write(uc, args[2], state, sizeof(state)) == UC_ERR_OK ? 0 : invalid_argument;
    }
    case 10:
        return keyboard_events(uc, input, args);
    case 11:
        return keyboard_format(uc, input, args[1]);
    case 13:
        if (input->acquired || args[1] == 0 || (args[2] != 6 && args[2] != 10)) {
            return invalid_argument;
        }
        input->window = args[1];
        return 0;
    default:
        return invalid_argument;
    }
}

static uint32_t joystick_format(uc_engine *uc, Win32Input *input, uint32_t address)
{
    uint32_t format[6], objects[64][4];
    if (input->joystick_acquired || address == 0 || uc_mem_read(uc, address, format, sizeof(format)) != UC_ERR_OK
        || format[0] != sizeof(format) || format[1] != sizeof(objects[0]) || format[2] != ABSOLUTE_AXES
        || format[3] != sizeof(JoystickState) || format[4] > 64 || format[5] == 0
        || uc_mem_read(uc, format[5], objects, format[4] * sizeof(objects[0])) != UC_ERR_OK) {
        return invalid_argument;
    }
    bool x = false, y = false;
    for (unsigned i = 0; i < format[4]; ++i) {
        if ((objects[i][2] & AXIS_OBJECT) != 0) {
            x |= objects[i][1] == 0;
            y |= objects[i][1] == sizeof(int32_t);
        }
    }
    if (!x || !y) {
        return invalid_argument;
    }
    input->joystick_formatted = true;
    return 0;
}

static uint32_t joystick_range(uc_engine *uc, const uint32_t *args)
{
    uint32_t header[4];
    if (args[1] != RANGE_PROPERTY || args[2] == 0
        || uc_mem_read(uc, args[2], header, sizeof(header)) != UC_ERR_OK
        || header[0] != sizeof(header) + 2 * sizeof(int32_t) || header[1] != sizeof(header)
        || header[3] != PROPERTY_BY_OFFSET) {
        return invalid_argument;
    }
    if (header[2] != 0 && header[2] != sizeof(int32_t)) {
        return object_not_found;
    }
    const int32_t range[] = {JOYSTICK_MIN, JOYSTICK_MAX};
    return uc_mem_write(uc, args[2] + sizeof(header), range, sizeof(range)) == UC_ERR_OK ? 0 : invalid_argument;
}

static int32_t stick_axis(uint8_t value)
{
    int32_t offset = (int32_t)value - 128;
    return offset < 0 ? offset * 256 : offset * JOYSTICK_MAX / 127;
}

static uint32_t read_joystick(uc_engine *uc, Win32Input *input, const uint32_t *args)
{
    if (!input->joystick_acquired) {
        return not_acquired;
    }
    if (args[1] != sizeof(JoystickState) || args[2] == 0) {
        return invalid_argument;
    }
    SceCtrlData pad;
    JoystickState state = {.pov = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX}};
    bool at_rest = false;
#if VITA_GOG_RACE_PLAY
    at_rest = input->menu_gui;
#endif
    const int sampled = read_pad(input, &pad);
#if VITA_GOG_RACE_PLAY
    if (sampled > 0) take_stick_push(input, &pad, sampled != PAD_SCRIPTED && stick_push_allowed(input));
#endif
    if (sampled > 0 && !at_rest) {
        state.axes[0] = stick_axis(pad.lx);
        state.axes[1] = stick_axis(pad.ly);
    }
    if (uc_mem_write(uc, args[2], &state, sizeof(state)) != UC_ERR_OK) {
        return invalid_argument;
    }
    if (input->joystick_reads++ == 0 || state.axes[0] < input->joystick_x_min) {
        input->joystick_x_min = state.axes[0];
    }
    if (input->joystick_reads == 1 || state.axes[0] > input->joystick_x_max) {
        input->joystick_x_max = state.axes[0];
    }
    return 0;
}

static uint32_t call_joystick(uc_engine *uc, Win32Input *input, unsigned slot, const uint32_t *args)
{
    switch (slot) {
    case 3: {
        uint32_t size;
        uint32_t caps[11] = {[0] = sizeof(caps), [1] = DEVICE_ATTACHED, [2] = JOYSTICK_TYPE, [3] = 2};
        if (args[1] == 0 || uc_mem_read(uc, args[1], &size, sizeof(size)) != UC_ERR_OK
            || (size != sizeof(caps) && size != 24)) {
            return invalid_argument;
        }
        caps[0] = size;
        return uc_mem_write(uc, args[1], caps, size) == UC_ERR_OK ? 0 : invalid_argument;
    }
    case 5:
        return joystick_range(uc, args);
    case 7:
        if (!input->joystick_formatted || input->joystick_window == 0) {
            return invalid_argument;
        }
        if (input->joystick_acquired) {
            return 1;
        }
        sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
        input->joystick_acquired = true;
        return 0;
    case 8:
        input->joystick_acquired = false;
        return 0;
    case 9:
        return read_joystick(uc, input, args);
    case 11:
        return joystick_format(uc, input, args[1]);
    case 13:
        if (input->joystick_acquired || args[1] == 0 || args[2] != 9) {
            return invalid_argument;
        }
        input->joystick_window = args[1];
        return 0;
    case 25:
        return input->joystick_acquired ? 0 : not_acquired;
    default:
        return invalid_argument;
    }
}

uint32_t win32_input_call(uc_engine *uc, Win32Input *input, unsigned interface, unsigned slot,
    const uint32_t *args, Win32GuestCallback *callback)
{
    uint32_t *refs = &input->input_refs;
    if (interface == WIN32_INPUT_KEYBOARD) {
        refs = &input->keyboard_refs;
    } else if (interface == WIN32_INPUT_JOYSTICK) {
        refs = &input->joystick_refs;
    }
    if (args[0] != object_address(interface) || *refs == 0) {
        return invalid_argument;
    }
    if (slot == 0) {
        uint8_t iid[16];
        if (args[1] == 0 || !write_u32(uc, args[2], 0)
            || uc_mem_read(uc, args[1], iid, sizeof(iid)) != UC_ERR_OK) {
            return invalid_argument;
        }
        const uint8_t *expected = interface == WIN32_INPUT_ROOT ? input_iid : device_iid;
        if (memcmp(iid, expected, sizeof(iid)) != 0 && memcmp(iid, unknown_iid, sizeof(iid)) != 0
            && (interface != WIN32_INPUT_JOYSTICK || memcmp(iid, device2_iid, sizeof(iid)) != 0)) {
            return no_interface;
        }
        if (!write_u32(uc, args[2], args[0])) {
            return invalid_argument;
        }
        ++*refs;
        return 0;
    }
    if (slot == 1) {
        return ++*refs;
    }
    if (slot == 2) {
        if (--*refs == 0) {
            if (interface == WIN32_INPUT_KEYBOARD) {
                call_keyboard(uc, input, 8, args);
                input->formatted = false;
                input->queue_limit = 0;
                input->window = 0;
            } else if (interface == WIN32_INPUT_JOYSTICK) {
                input->joystick_acquired = false;
                input->joystick_formatted = false;
                input->joystick_window = 0;
            }
        }
        return *refs;
    }
    if (interface == WIN32_INPUT_KEYBOARD) {
        return call_keyboard(uc, input, slot, args);
    }
    if (interface == WIN32_INPUT_JOYSTICK) {
        return call_joystick(uc, input, slot, args);
    }
    if (slot == 3) {
        uint8_t guid[sizeof(keyboard_guid)];
        if (args[1] == 0 || args[3] != 0 || !write_u32(uc, args[2], 0)
            || uc_mem_read(uc, args[1], guid, sizeof(guid)) != UC_ERR_OK) {
            return invalid_argument;
        }
        if (memcmp(guid, keyboard_guid, sizeof(guid)) == 0 && write_u32(uc, args[2], object_address(WIN32_INPUT_KEYBOARD))) {
            ++input->keyboard_refs;
        } else if (memcmp(guid, joystick_guid, sizeof(guid)) == 0
            && write_u32(uc, args[2], object_address(WIN32_INPUT_JOYSTICK))) {
            ++input->joystick_refs;
        } else {
            return object_not_found;
        }
        return 0;
    }
    return slot == 4 ? enumerate_devices(uc, args, callback) : invalid_argument;
}
