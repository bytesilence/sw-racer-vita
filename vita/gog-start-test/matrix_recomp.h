#ifndef VITA_MATRIX_RECOMP_H
#define VITA_MATRIX_RECOMP_H

#include <stdbool.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

bool matrix_recomp_install(uc_engine *uc, FILE *log);
void matrix_recomp_race_start(void);
void matrix_recomp_presented(void);

#endif
