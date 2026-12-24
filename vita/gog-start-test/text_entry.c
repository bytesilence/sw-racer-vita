#include "text_entry.h"

#include <ctype.h>
#include <inttypes.h>
#include <psp2/common_dialog.h>
#include <psp2/ime_dialog.h>
#include <stdatomic.h>
#include <string.h>

// The game's text field (class 9, swrUI_TextEntryProc 0x416370) takes virtual keys through the window procedure: letters, digits and
// the space as they are, Backspace, Enter to accept and Escape to get the old text back.
enum { TEXT_ACTIVE = 0x004d87c8, FOCUSED_ELEMENT = 0x004d8794, MOUSE_CAPTURE = 0x004d8790, ELEMENT_CLASS = 0x18, TEXT_CLASS = 9, ELEMENT_TEXT = 0x4d4,
    ELEMENT_MAXIMUM = 0x534 };
enum { KEY_BACKSPACE = 0x08, KEY_ENTER = 0x0d, KEY_ESCAPE = 0x1b, KEY_END = 0x23 };
enum { NAME_LIMIT = 64, KEY_LIMIT = 2 * NAME_LIMIT + 4 };

typedef enum { FIELD_IDLE, FIELD_DIALOG, FIELD_TYPING, FIELD_DONE } FieldState;

static FILE *log_file;
static FieldState state;
static uint32_t element;
static SceWChar16 title[16], initial[NAME_LIMIT + 1], typed[NAME_LIMIT + 1];
static uint8_t keys[KEY_LIMIT];
static unsigned key_count, key_next, polls;
static bool released;
static atomic_bool dialog_open, pad_taken;

void text_entry_log(FILE *log)
{
    log_file = log;
}

bool text_entry_dialog_open(void)
{
    return atomic_load_explicit(&dialog_open, memory_order_acquire);
}

void text_entry_filter_pad(SceCtrlData *pad)
{
    if (!atomic_load_explicit(&pad_taken, memory_order_acquire)) return;
    if (!text_entry_dialog_open() && !pad->buttons) atomic_store_explicit(&pad_taken, false, memory_order_release);
    pad->buttons = 0;
    pad->lx = pad->ly = pad->rx = pad->ry = 128;
}

static uint32_t word(uc_engine *uc, uint32_t address)
{
    uint32_t value = 0;
    uc_mem_read(uc, address, &value, sizeof(value));
    return value;
}

static unsigned field_text(uc_engine *uc, char text[NAME_LIMIT + 1])
{
    const uint32_t address = word(uc, element + ELEMENT_TEXT);
    unsigned length = 0;
    while (address && length < NAME_LIMIT && uc_mem_read(uc, address + length, text + length, 1) == UC_ERR_OK && text[length]) ++length;
    text[length] = 0;
    return length;
}

static bool open_dialog(uc_engine *uc)
{
    static bool configured;
    if (!configured) {
        SceCommonDialogConfigParam config;
        sceCommonDialogConfigParamInit(&config);
        const int status = sceCommonDialogSetConfigParam(&config);
        fprintf(log_file, "text_entry_config=%08x\n", (unsigned)status);
        configured = true;
    }
    char text[NAME_LIMIT + 1];
    const unsigned length = field_text(uc, text);
    for (unsigned i = 0; i <= length; ++i) initial[i] = (uint8_t)text[i];
    static const char caption[] = "Name";
    for (unsigned i = 0; i < sizeof(caption); ++i) title[i] = (uint8_t)caption[i];
    memset(typed, 0, sizeof(typed));
    uint32_t maximum = word(uc, element + ELEMENT_MAXIMUM);
    if (!maximum || maximum > NAME_LIMIT) maximum = NAME_LIMIT;
    SceImeDialogParam parameters;
    sceImeDialogParamInit(&parameters);
    parameters.supportedLanguages = SCE_IME_LANGUAGE_ENGLISH | SCE_IME_LANGUAGE_GERMAN;
    parameters.languagesForced = SCE_TRUE;
    parameters.type = SCE_IME_TYPE_BASIC_LATIN;
    parameters.option = SCE_IME_OPTION_NO_ASSISTANCE;
    parameters.dialogMode = SCE_IME_DIALOG_DIALOG_MODE_WITH_CANCEL;
    parameters.textBoxMode = SCE_IME_DIALOG_TEXTBOX_MODE_WITH_CLEAR;
    parameters.title = title;
    parameters.maxTextLength = maximum;
    parameters.initialText = initial;
    parameters.inputTextBuffer = typed;
    const int status = sceImeDialogInit(&parameters);
    fprintf(log_file, "text_entry=open element=%08" PRIx32 " length=%u maximum=%" PRIu32 " status=%08x\n", element, length, maximum,
        (unsigned)status);
    return status >= 0;
}

static void close_dialog(uc_engine *uc)
{
    SceImeDialogResult result;
    memset(&result, 0, sizeof(result));
    sceImeDialogGetResult(&result);
    sceImeDialogTerm();
    atomic_store_explicit(&dialog_open, false, memory_order_release);
    key_count = key_next = 0;
    released = false;
    unsigned accepted = 0;
    char name[NAME_LIMIT + 1];
    for (unsigned i = 0; i < NAME_LIMIT && typed[i]; ++i) {
        // The game knows capital letters, digits and the space, and no space in front.
        const int letter = typed[i] < 128 ? toupper(typed[i]) : 0;
        if (isalnum(letter) || (letter == ' ' && accepted)) name[accepted++] = (char)letter;
    }
    while (accepted && name[accepted - 1] == ' ') --accepted;
    if (result.button == SCE_IME_DIALOG_BUTTON_ENTER && accepted) {
        char old[NAME_LIMIT + 1];
        const unsigned length = field_text(uc, old);
        keys[key_count++] = KEY_END;
        for (unsigned i = 0; i < length; ++i) keys[key_count++] = KEY_BACKSPACE;
        for (unsigned i = 0; i < accepted; ++i) keys[key_count++] = (uint8_t)name[i];
        keys[key_count++] = KEY_ENTER;
    } else {
        keys[key_count++] = KEY_ESCAPE;
    }
    fprintf(log_file, "text_entry=closed button=%d accepted=%u keys=%u\n", (int)result.button, accepted, key_count);
    fflush(log_file);
}

TextEntryAction text_entry_poll(uc_engine *uc, uint32_t *value)
{
    if (!log_file) return TEXT_ENTRY_NOTHING;
    if (state == FIELD_IDLE || state == FIELD_DONE) {
        const bool active = word(uc, TEXT_ACTIVE) != 0;
        const uint32_t focused = active ? word(uc, FOCUSED_ELEMENT) : 0;
        if (!active || !focused) {
            state = FIELD_IDLE;
            return TEXT_ENTRY_NOTHING;
        }
        if ((state == FIELD_DONE && focused == element) || word(uc, focused + ELEMENT_CLASS) != TEXT_CLASS) return TEXT_ENTRY_NOTHING;
        element = focused;
        if (!open_dialog(uc)) {
            state = FIELD_DONE;
            return TEXT_ENTRY_NOTHING;
        }
        atomic_store_explicit(&pad_taken, true, memory_order_release);
        atomic_store_explicit(&dialog_open, true, memory_order_release);
        state = FIELD_DIALOG;
        return TEXT_ENTRY_NOTHING;
    }
    if (state == FIELD_DIALOG) {
        if (++polls % 4 || sceImeDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED) return TEXT_ENTRY_NOTHING;
        close_dialog(uc);
        state = FIELD_TYPING;
    }
    if (key_next < key_count) {
        *value = keys[key_next++];
        return TEXT_ENTRY_KEY;
    }
    // Escape hides the field but leaves it active: on the PC the next mouse click takes the keyboard away from it. Here the cross
    // button is the Enter key of the game's own keyboard poll, which an active field switches off: nothing worked any more (09.97).
    if (!released && word(uc, TEXT_ACTIVE)) {
        released = true;
        fputs("text_entry=released\n", log_file);
        *value = element;
        return TEXT_ENTRY_RELEASE;
    }
    state = FIELD_DONE;
    // The field also holds the mouse (swrUI_SetUI5), and every click went to it although pointer and focus were on OK: the cross
    // button opened the keyboard again. The game clears this with 0x415010 when a mouse button comes up.
    const uint32_t nothing = 0;
    uc_mem_write(uc, MOUSE_CAPTURE, &nothing, sizeof(nothing));
    return TEXT_ENTRY_DONE;
}
