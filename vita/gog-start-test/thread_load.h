#pragma once

#include <psp2/kernel/threadmgr.h>
#include <stdio.h>

// 18. Dezember 2026 (Punkt 61, Wunsch des Nutzers: Auslastung der Kerne bewerten): run time of the port's threads over a race.
void thread_load_note(const char *name, SceUID thread);
void thread_load_begin(void);
void thread_load_report(FILE *log);
