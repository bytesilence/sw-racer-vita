#ifndef VITA_GOG_FACE_PACK_LIVE_H
#define VITA_GOG_FACE_PACK_LIVE_H

#include "clip_geometry.h"
#include "face_pack.h"

#include <stdio.h>

bool face_pack_install(uc_engine *uc, FILE *log, ClipImage image);
void face_pack_race_start(void);
bool face_pack_verification_pending(void);
void face_pack_presented(bool driving);
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
void face_list_stream_scene_begin(uc_engine *uc);
void face_list_stream_scene_stage(bool final);
void face_list_stream_shutdown(void);
#endif
#if VITA_GOG_RACE_PLAY
void face_pack_hangar(bool preview, bool accelerated);
// 10.35: the face lists of the menus passed (failed) their check against the x86 packer: only then may CPU2 pack them
// (race_tick.c menu_image_blocked).
bool face_pack_hangar_lists_ready(void);
bool face_pack_hangar_lists_failed(void);
void face_pack_boonta_begin(void);
void face_pack_boonta_end(void);
enum { BOONTA_FACE_WORLD = 1, BOONTA_FACE_HUD = 2 };
unsigned face_pack_boonta_take_kind(unsigned vertices, unsigned indices);
void face_pack_hud_frame(void);
void face_pack_hud_quad_frame(void);
void face_pack_hud_quad_note(uint32_t xyz);
void face_pack_hud_packet_forget(uint32_t xyz);
void face_pack_hud_packet_note(uint32_t xyz, uint32_t material, uint32_t near, uint32_t flags,
    const uint32_t uv_bias[2], uint16_t compare, const PackedVertex vertices[4]);
unsigned face_pack_hud_quad_count(void);
void face_pack_hud_mark(bool begin);
const uint8_t *face_pack_hud_take(unsigned vertices, unsigned indices);
#endif
#if VITA_GOG_FACE_LIST_BATCH
enum { FACE_LIST_STACK_PREFIX = 0x68, FACE_LIST_STACK_BYTES = 0x74 };
#endif
#if VITA_GOG_RACE_LIST
typedef struct {
    uint32_t frame, face, near_bits, vertex_count, index_count;
    uint16_t status;
    uint32_t *mapped_locals;
    bool private_output;
} FaceListState;

bool face_list_recompiled(uc_engine *uc, FaceListState *state);
#if VITA_GOG_RACE_PLAY && VITA_GOG_FACE_LIST_BATCH
#include "render_thread.h"
void face_list_hud_text_packets(bool enabled);
void face_list_outer_tail(bool active);
const RenderFaceList *face_list_worker_draw(bool original_buffers, unsigned vertices, unsigned indices, bool allow_screen);
#endif
#endif

#endif
