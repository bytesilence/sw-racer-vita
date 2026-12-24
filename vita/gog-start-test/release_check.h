#ifndef RELEASE_CHECK_H
#define RELEASE_CHECK_H

#include <stdbool.h>

// Release builds (23 December 2026): before the game starts, check the game files and the shader compiler. If something is
// missing, show a system message that says what to do, and return false (the game then ends). Test builds do not call it.
bool release_check_start(void);

#endif
