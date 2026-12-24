#pragma once

#include <stdbool.h>
#include <stdio.h>

// 18. Dezember 2026 (Punkt 61, Entscheidung des Nutzers): a helper thread that takes work off CPU2 (RacerSceneDispatch, 90 % busy in
// the race). It runs on core 3 (mask 0x80000, needs CapUnlocker); where the system refuses core 3 it runs on core 0 below RacerRender.
// Work: the own pod's relight (world_renderer.c, world_renderer_pod_light_help); with marker handoff-helper also the page copy of the
// handoff (frame_image_help_handoff, slower as a third copier, see race_tick.c). Every piece of work can also be done by the thread that
// waits for it, so a late helper costs nothing.
enum { CORE3_HELPER_POD_LIGHT = 1, CORE3_HELPER_HANDOFF = 2 };

bool core3_helper_start(FILE *log);
bool core3_helper_running(void);
int core3_helper_core(void);  // 3, 0, or -1 while it does not run
void core3_helper_wake(unsigned work);
void core3_helper_report(FILE *log);
