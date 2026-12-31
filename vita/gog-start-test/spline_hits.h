#ifndef VITA_GOG_SPLINE_HITS_H
#define VITA_GOG_SPLINE_HITS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// 11.74: at every load the game sends one ray down from ten places per point of the course line, to know the mesh below (0x47ea20, called
// from 0x47f6f0). That is 0.03 to 1.1 s of the load, and the answer depends on the course alone. The port keeps it on the memory card:
// for every ray the mesh as its distance from the root of the course model, 0 for none. No address of the guest and no picture data.
// The game still calculates everything else. One ray in SPLINE_HITS_CHECK_EVERY runs in spite of that, others at every load.
// Mac: tools/auswertung/streckentreffer-pruefstand.sh. Marker course-hits-off: every ray at every load, as until 11.73.
enum {
    SPLINE_HITS_SAMPLE = 0x47ea20,  // the function for one place; without leading zeros, it is no special address of the generator
    SPLINE_HITS_MAX = 4096,         // the longest course has 1870
    SPLINE_HITS_CHECK_EVERY = 20,
    SPLINE_HITS_MAGIC = 0x54494843, SPLINE_HITS_FORMAT = 1,
};

// What the answers depend on. The model is compared by its content, with its pointers relative (spline_hits_model_part).
typedef struct {
    uint32_t model_id;
    uint32_t all, any;  // 0x50c5dc and 0x4c177c: which parts of the model belong to this course (all of these flags, one of those)
    uint32_t unused;    // 0, so that no undefined bytes reach the file
    uint64_t code, model, line;
} SplineHitsKey;

typedef struct {
    uint32_t magic, format, count, checksum;
    SplineHitsKey key;
    uint32_t hits[SPLINE_HITS_MAX];
} SplineHitsFile;

typedef enum {
    SPLINE_HITS_OFF,     // the game calculates, nobody listens
    SPLINE_HITS_RECORD,  // the game calculates, the answers are written down
    SPLINE_HITS_STORED,  // the answers come from the file
    SPLINE_HITS_FAILED,  // they did not fit: the model is as before the call, the function has to run again
} SplineHitsMode;

// Memory of the guest and the real ray. All return false if it is not possible.
typedef struct {
    bool (*read)(uint32_t address, void *out, size_t bytes);
    bool (*write)(uint32_t address, const void *in, size_t bytes);
    bool (*ray)(uint32_t cursor, uint32_t root, uint32_t *mesh);
} SplineHitsHost;

uint64_t spline_hits_mix(uint64_t hash, const void *data, size_t bytes);
// Words of a loaded model, which lies at [begin, end). moved: one bit for each of them, the highest bit first, as the loader keeps it at
// 0xe6b180. A pointer into the model counts by its distance, every other address of the guest only as such.
uint64_t spline_hits_model_part(uint64_t hash, const uint32_t *words, unsigned count, const uint32_t *moved, uint32_t begin, uint32_t end);

// file: NULL if there is none. phase: which rays are checked. Returns STORED or RECORD.
SplineHitsMode spline_hits_begin(const SplineHitsHost *host, const SplineHitsKey *key, uint32_t root, const SplineHitsFile *file,
    size_t bytes, unsigned phase);
// Before each call of 0x47ea20, esp at its return address. True: done, it only has to return. False: it has to run, then _ran.
bool spline_hits_sample(uint32_t esp);
void spline_hits_ran(void);
// done: 0x47f6f0 came to its end. RECORD: *file is ready to be stored (NULL: these answers cannot be). OFF: nobody asked for an answer.
SplineHitsMode spline_hits_end(bool done, const SplineHitsFile **file, size_t *bytes);
unsigned spline_hits_checked(void);
unsigned spline_hits_calls(void);
const char *spline_hits_reason(void);  // why a file was not used or did not fit

#ifdef __vita__
#include <unicorn/unicorn.h>
void spline_hits_open(FILE *log);
void spline_hits_model_loaded(uc_engine *uc, uint32_t id, uint32_t header);  // after 0x448780
void spline_hits_start(uc_engine *uc, uint32_t stack);                       // before 0x47f6f0
bool spline_hits_finish(bool done);                                          // after it; true: run it again
void spline_hits_picture(bool race);  // every picture shown; new answers go to the card when the player is back in a menu
void spline_hits_close(void);
// race_native.c: the translation of 0x47ea20 or, during a course line, the function in front of it.
void (*spline_hits_translation(void (*run)(void *cpu)))(void *cpu);
#endif

#endif
