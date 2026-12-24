#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef enum {
    HUD_SPRITE_ORIGINAL,
    HUD_SPRITE_RECORD,
    HUD_SPRITE_REUSED,
} HudSpriteResult;

void hud_sprite_cache_frame(FILE *report);
HudSpriteResult hud_sprite_cache_begin(unsigned id, uint32_t load, uint32_t stack, uint16_t control, uint16_t *status);
void hud_sprite_cache_write(uint32_t address, size_t bytes);
void hud_sprite_cache_end(bool completed, uint16_t status);
void hud_sprite_cache_report(FILE *report, unsigned frame);
