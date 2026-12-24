#ifndef RACER_TEXT_ENTRY_H
#define RACER_TEXT_ENTRY_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <psp2/ctrl.h>
#include <unicorn/unicorn.h>

// The keyboard of the Vita for the text fields of the game's menus (pilot name, names of saved settings).
void text_entry_log(FILE *log);
typedef enum {
    TEXT_ENTRY_NOTHING,
    TEXT_ENTRY_KEY,      // value is a virtual key to send
    TEXT_ENTRY_RELEASE,  // value is the text field that has to let go of the keyboard
    TEXT_ENTRY_DONE,     // the game has taken the text or the cancellation
} TextEntryAction;
// Game thread, once per message poll: opens the keyboard for an active text field.
TextEntryAction text_entry_poll(uc_engine *uc, uint32_t *value);
// Any thread: the dialog is on the screen and needs the picture swap that draws it.
bool text_entry_dialog_open(void);
// Any thread: the pad belongs to the dialog, afterwards until every button is up once.
void text_entry_filter_pad(SceCtrlData *pad);

#endif
