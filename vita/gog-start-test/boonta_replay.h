#pragma once

#include <stdbool.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

bool boonta_replay_begin(FILE *log, unsigned first_frame);
bool boonta_replay_begin_sparse(FILE *log, unsigned count);
bool boonta_replay_select(unsigned frame);
bool boonta_replay_selected(unsigned frame);
bool boonta_replay_before(uc_engine *uc, unsigned frame);
bool boonta_replay_after(uc_engine *uc, unsigned frame);
unsigned boonta_replay_reference_image(unsigned frame);
unsigned boonta_replay_frames(void);
unsigned boonta_replay_frame(unsigned index);
bool boonta_replay_restore(uc_engine *uc, unsigned index);
void boonta_replay_close(void);
