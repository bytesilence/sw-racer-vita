// 12.18 (point 92): the two walks of the race tick through the tree of the course model as C, for a ray (444bf0) and a ball (4440e0).
// The game asks them for the ground, walls and obstacles of every pod in every picture. Nearly every group of meshes lies outside the box
// of the question, so the walk mostly reads one box after the other; as a translation it takes three calls and the game's stack for each.
// On Dethro's Revenge the pods find no ground in the mesh below them for the first six seconds and walk the whole tree instead: the tick
// took 26 ms there instead of 13.
//
// The C only leaves out what is outside. A group with a mesh inside the box, a moved node and the first group after one go to the
// translation, with the same arguments. Same words in the game's memory as the original, except on its stack below esp.
//
// Checked while it runs: one walk in TREE_WALK_YOUNG at the beginning of every race, until TREE_WALK_CHECKS are equal, and one in
// TREE_WALK_EVERY later run twice and have to leave the same results. After a difference only the translations run.
// Mac: tools/auswertung/baumlauf-pruefstand.sh. Marker tree-walk-old: translations only, as until 12.17.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

// Without leading zeros: they are no special addresses of the generator.
enum { TREE_WALK_RAY = 0x444bf0, TREE_WALK_BALL = 0x4440e0, TREE_WALK_CHECKS = 128, TREE_WALK_YOUNG = 8,
    TREE_WALK_EVERY = 1024 };

void tree_walk_start(FILE *log, bool old);
void tree_walk_race(void);  // a course is loaded: check again
// race_tick.c race_native_bridge, cpu->esp at the return address. False: nothing has happened, the translation runs.
bool tree_walk_bridge(void *cpu, uint32_t target);
void tree_walk_report(FILE *log);
