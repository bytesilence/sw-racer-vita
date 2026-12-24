#ifndef VITA_WIN32_NLS_H
#define VITA_WIN32_NLS_H

#include <stdint.h>
#include <unicorn/unicorn.h>

enum { WIN32_ANSI_CODEPAGE = 1252 };

uint32_t win32_get_cp_info(uc_engine *uc, const uint32_t *args);
uint32_t win32_multibyte_to_wide(uc_engine *uc, const uint32_t *args);
uint32_t win32_wide_to_multibyte(uc_engine *uc, const uint32_t *args);
uint32_t win32_get_string_type(uc_engine *uc, const uint32_t *args);
uint32_t win32_map_string(uc_engine *uc, const uint32_t *args);

#endif
