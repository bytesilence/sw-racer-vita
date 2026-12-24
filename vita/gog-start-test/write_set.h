#pragma once

#include <stdio.h>

// Diagnostic (point 11, marker write-set): which guest memory the scene, the final lists and the input plus tick write in a
// race frame. Decides whether CPU2 can build the 3D scene of frame N while CPU1 runs the tick of frame N+1.
typedef enum { WRITE_SET_SCENE, WRITE_SET_LISTS, WRITE_SET_TICK, WRITE_SET_KINDS } WriteSetKind;

void write_set_configure(FILE *log);
// Called where a part begins; compares everything the part before it wrote.
void write_set_begin(WriteSetKind part, unsigned race_frame);
void write_set_report(void);
