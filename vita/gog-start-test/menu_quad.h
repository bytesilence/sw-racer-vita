#ifndef VITA_GOG_MENU_QUAD_H
#define VITA_GOG_MENU_QUAD_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

bool menu_quad_install(uc_engine *uc, FILE *log);
void menu_quad_frame(int screen, bool driving);
void menu_quad_race_hud(bool active);
unsigned menu_quad_native_count(void);

enum { MENU_QUAD_ENTRY = 0x004329c0, MENU_QUAD_RETURN = 0x0042dddf };

typedef struct {
    uint32_t eax, ecx, edx, esp, flags;
    uint16_t status;
} MenuQuadRegisters;

bool menu_quad_arm_boundary(uint32_t address);
bool menu_quad_arm(uint32_t address, MenuQuadRegisters *registers, uint16_t control, bool fpu_empty);
void menu_quad_hud_glyphs(bool active);
bool menu_quad_glyph_boundary(uint32_t address);
bool menu_quad_glyph(uint32_t address, MenuQuadRegisters *registers, uint16_t control,
    bool fpu_empty, uint32_t *resume);
unsigned menu_quad_glyph_count(void);

#endif
