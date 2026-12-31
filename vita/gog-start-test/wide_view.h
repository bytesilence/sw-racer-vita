#ifndef VITA_GOG_WIDE_VIEW_H
#define VITA_GOG_WIDE_VIEW_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

// Widescreen (08.44): choose the screen format once at start (marker screen-4x3
// keeps the old 4:3 picture) and log it.
void wide_view_install(FILE *log);

// Before each scene: widen the game's horizontal view for a full-screen viewport so
// the side strips of the 960 × 544 target show the scene. The vertical view and
// the projection (focal length, centre) stay as the game computed them.
void wide_view_scene(uc_engine *uc, uint32_t viewport);

// Punkt 12 (10.40): das Renn-HUD im Breitbild. distribute rückt jedes Element um den auf seiner Seite hinzugekommenen
// Platz nach außen (Standard, Marker hud-wide-off schaltet ab), top_edge setzt die obere Leiste an den oberen Rand
// (Standard seit 10.55, Marker hud-top-off schaltet ab). Hängt zwei Unicorn-Haken an Anfang und Rücksprung der Bildfunktion; vor race_tick_install aufrufen.
void wide_view_hud_install(uc_engine *uc, bool distribute, bool top_edge, FILE *log);

// Sprites des Renn-HUD: Plan vor der Bildfunktion (Sprite-Tabelle, Stand des Flächen-Caches), nach ihr die neuen Flächen der
// Sprites verschieben oder dehnen. Je Ausführungsort ein eigener Stand: Spielthread (die Haken oben) und Kern 2 (race_tick.c,
// um run_region_body des Bildes). Speicher über race_tick_mapped_read/race_tick_mapped_write des aufrufenden Threads.
typedef enum { WIDE_HUD_GAME, WIDE_HUD_WORKER, WIDE_HUD_CONTEXTS } WideHudContext;
void wide_view_hud_faces_begin(WideHudContext context);
void wide_view_hud_faces_end(WideHudContext context);
// Vor der Ausgabe einer Liste mitten im Bild (volle Liste), face: eine Fläche darin. Außerhalb von begin und end ohne Wirkung.
void wide_view_hud_faces_drawing(WideHudContext context, uint32_t face);

#endif
