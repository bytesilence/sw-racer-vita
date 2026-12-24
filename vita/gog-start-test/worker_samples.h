// Diagnostic build: where CPU2 is while it builds a picture (point 11, stage B). Set RACE_WORKER_SAMPLES to 1, the marker is not
// needed. A thread on core 3 reads race_worker_where every few hundred microseconds, the report lists the hits per place.
#pragma once

#include <stdint.h>

#ifndef RACE_WORKER_SAMPLES
#define RACE_WORKER_SAMPLES 0
#endif

// 0 no picture. A translated function: its address. The dispatcher and the C code at an address: that address | 0x80000000
// (0x80000000 | 0x5000xxxx is a Direct3D call). A lifted block of the old path: its address | 0x20000000. Others: see the enum.
enum { WORKER_AT_HOOK = 0x80000000u, WORKER_AT_BLOCK = 0x20000000u, WORKER_AT_HELP = 0x40000001u, WORKER_AT_BEGIN, WORKER_AT_END, WORKER_AT_COLD, WORKER_AT_JOB,
    // Parts of the hand-written C, as a scope (WORKER_SCOPE): names in tools/auswertung/kern2-proben.py.
    WORKER_IN_TRANSFORM = 0x40000010u, WORKER_IN_SETUP, WORKER_IN_LIT, WORKER_IN_FACES, WORKER_IN_POD, WORKER_IN_COARSE, WORKER_IN_ROOT,
    WORKER_IN_SUBTREE, WORKER_IN_PLACE, WORKER_IN_WORLD_BEGIN, WORKER_IN_WORLD_END, WORKER_IN_REPLACES, WORKER_IN_RECORDS, WORKER_IN_PLAN, WORKER_IN_CULL,
    // Steps inside "Mesh: Flächen" (mesh_face_batch.c; 10.64 used the same numbers, 11.15 adds 46-50).
    WORKER_IN_MESH_HEAD, WORKER_IN_MESH_INPUTS, WORKER_IN_MESH_GROUP, WORKER_IN_MESH_SIDE, WORKER_IN_MESH_STAGE, WORKER_IN_MESH_FINISH,
    WORKER_IN_MESH_PUBLISH,
    WORKER_IN_MESH_BOUNDED = 0x4000003eu, WORKER_IN_FACE_READ, WORKER_IN_FACE_PROJECT, WORKER_IN_MESH_VERIFY, WORKER_IN_MESH_TRACE,
    // 11.17: the header of a mesh in parts, the frame around it, the cache entry of a face, the second pass (marker mesh-face-twice).
    WORKER_IN_HEAD_CAMERA, WORKER_IN_HEAD_FRUSTUM, WORKER_IN_HEAD_FLAGS, WORKER_IN_HEAD_STREAMS, WORKER_IN_MESH_ENTRY,
    WORKER_IN_FACE_ENTRY, WORKER_IN_MESH_AGAIN,
    // 11.20 (Punkt 61, Gegner-Pods): inside "Pod nativ" (world_renderer.c). A found pod root (placement, view), then the walk in parts,
    // the opponents' first, the own pod's WORKER_POD_OWN later in the same order; nested nodes of the own pod drawn in parts.
    WORKER_IN_POD_FIND, WORKER_IN_OPP_WALK, WORKER_IN_OPP_LOD, WORKER_IN_OPP_MATRIX, WORKER_IN_OPP_RETAIN, WORKER_IN_OPP_STAGE,
    WORKER_IN_OPP_LEAF, WORKER_IN_OPP_LIGHT, WORKER_IN_OPP_FINISH,
    WORKER_IN_OWN_WALK, WORKER_IN_OWN_LOD, WORKER_IN_OWN_MATRIX, WORKER_IN_OWN_RETAIN, WORKER_IN_OWN_STAGE,
    WORKER_IN_OWN_LEAF, WORKER_IN_OWN_LIGHT, WORKER_IN_OWN_FINISH, WORKER_IN_POD_NESTED };
enum { WORKER_POD_OWN = WORKER_IN_OWN_WALK - WORKER_IN_OPP_WALK };
// 11.20: the context of a sample on top of its place: 1 inside an opponent pod the original draws (in parts or whole), 2 inside an
// own-pod branch the original draws (root, parts, effects). The report lists these samples per place once more.
enum { WORKER_CONTEXT_NONE, WORKER_CONTEXT_OPPONENT, WORKER_CONTEXT_OWN };
#if RACE_WORKER_SAMPLES
extern volatile uint32_t race_worker_where;
extern volatile uint32_t race_game_where;  // the same for the game thread in the tick, prelude and occlusion regions; 0 outside
extern volatile uint32_t race_worker_context;
#define WORKER_WHERE(place) (race_worker_where = (place))
#define WORKER_CONTEXT(kind) (race_worker_context = (kind))
static inline void worker_scope_end(const uint32_t *before) { race_worker_where = *before; }
#define WORKER_SCOPE(place) const uint32_t worker_scope_before __attribute__((cleanup(worker_scope_end))) = race_worker_where; \
    race_worker_where = (place)
#else
#define WORKER_WHERE(place) ((void)0)
#define WORKER_CONTEXT(kind) ((void)0)
#define WORKER_SCOPE(place) ((void)0)
#endif

// 11.33 diagnostic build (Hauptliste 1): how often the memory helpers of the hand-written paths run, per thread (0 game thread,
// 1 CPU2's picture thread, 2 any other). Set RACE_READ_COUNTS to 1 (build/stand-1133-diagnose); race_tick.c prints the lines
// read_counts every 128 presented frames (tools/auswertung/kern1-zuordnung.py).
#ifndef RACE_READ_COUNTS
#define RACE_READ_COUNTS 0
#endif
enum { RACE_COUNT_MAPPED_READ, RACE_COUNT_MAPPED_WRITE, RACE_COUNT_READ, RACE_COUNT_WRITE, RACE_COUNT_RESOLVE, RACE_COUNT_GET,
    RACE_COUNT_SPAN_HIT, RACE_COUNT_MESH_INPUT, RACE_COUNTS };
#if RACE_READ_COUNTS
extern unsigned race_read_counts[3][RACE_COUNTS];
extern uintptr_t race_read_count_owner[2];
static inline unsigned race_read_count_thread(void)
{
    uintptr_t key = 0;
#if defined(__arm__)
    __asm__ volatile ("mrc p15, 0, %0, c13, c0, 3" : "=r"(key));
#endif
    return key == race_read_count_owner[0] ? 0 : key == race_read_count_owner[1] ? 1 : 2;
}
#define RACE_READ_COUNT(kind) (++race_read_counts[race_read_count_thread()][kind])
#else
#define RACE_READ_COUNT(kind) ((void)0)
#endif
