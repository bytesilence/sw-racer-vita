#include "spline_hits.h"

#include <string.h>

// 0x47ea20 and what it touches. The table holds ten meshes per point of the line; pods look up the mesh below them there (0x47f890).
enum {
    HIT_TABLE = 0xe23240, HIT_TABLE_WORDS = 2500,
    MESH_BEHAVIOR = 0x04, MESH_FIRST = 0x3c, SHARED_BEHAVIOR = 0x4c7be8, CROSSED_TWICE = 8,
    BOTH_SIDES = 0x50c5c8,
    CURSOR_LINE = 0, CURSOR_PART = 8, CURSOR_NODE = 0x10, CURSOR_BRANCH = 0x2c,
    LINE_NODES = 0x0c, NODE_BYTES = 84, NODE_POINTS = 0x42,
    GUEST_LOW = 0x60000000, GUEST_HIGH = 0x64000000,  // where the port maps the heaps of the game
    UNDO_MAX = 1024,                                  // two per mesh; the busiest course changes 174
};

static struct {
    const SplineHitsHost *host;
    SplineHitsMode mode;
    SplineHitsFile file;
    uint32_t root, index;
    unsigned calls, checked, phase, undone;
    bool storable;
    const char *reason;
    struct { uint32_t address, value, bytes; } undo[UNDO_MAX];
} line;

uint64_t spline_hits_mix(uint64_t hash, const void *data, size_t bytes)
{
    const uint8_t *from = data;
    for (; bytes >= 4; bytes -= 4, from += 4) {
        uint32_t word;
        memcpy(&word, from, sizeof(word));
        hash = (hash ^ word) * 0x100000001b3ull;
        hash ^= hash >> 32;
    }
    for (; bytes; --bytes) hash = (hash ^ *from++) * 0x100000001b3ull;
    return hash;
}

uint64_t spline_hits_model_part(uint64_t hash, const uint32_t *words, unsigned count, const uint32_t *moved, uint32_t begin, uint32_t end)
{
    for (unsigned i = 0; i < count; ++i) {
        uint32_t value = words[i];
        const bool pointer = moved[i / 32] >> (31 - i % 32) & 1;
        if (pointer && value >= begin && value < end) value = 0xa0000000u | (value - begin);
        else if (value >= GUEST_LOW && value < GUEST_HIGH) value = 0xb0000000u;  // a texture or its palette: elsewhere at every start
        hash = spline_hits_mix(hash, &value, sizeof(value));
    }
    return hash;
}

static uint32_t checksum(const SplineHitsFile *file)
{
    const uint64_t hash = spline_hits_mix(spline_hits_mix(file->count, &file->key, sizeof(file->key)), file->hits,
        file->count * sizeof(file->hits[0]));
    return (uint32_t)(hash ^ hash >> 32);
}

static const char *refuse(const SplineHitsFile *file, size_t bytes, const SplineHitsKey *key)
{
    const size_t head = offsetof(SplineHitsFile, hits);
    if (!file) return "none";
    if (bytes < head || file->magic != SPLINE_HITS_MAGIC) return "foreign";
    if (file->format != SPLINE_HITS_FORMAT) return "format";
    if (!file->count || file->count > SPLINE_HITS_MAX || bytes != head + file->count * sizeof(file->hits[0])) return "length";
    if (file->checksum != checksum(file)) return "checksum";
    if (file->key.model_id != key->model_id || file->key.all != key->all || file->key.any != key->any
        || file->key.code != key->code || file->key.model != key->model || file->key.line != key->line) return "key";
    return NULL;
}

SplineHitsMode spline_hits_begin(const SplineHitsHost *host, const SplineHitsKey *key, uint32_t root, const SplineHitsFile *file,
    size_t bytes, unsigned phase)
{
    line.host = host;
    line.root = root;
    line.calls = line.checked = line.undone = 0;
    line.phase = phase % SPLINE_HITS_CHECK_EVERY;
    line.storable = true;
    line.reason = refuse(file, bytes, key);
    if (!line.reason) {
        memcpy(&line.file, file, bytes);
        line.reason = "";
        return line.mode = SPLINE_HITS_STORED;
    }
    line.file.magic = SPLINE_HITS_MAGIC;
    line.file.format = SPLINE_HITS_FORMAT;
    line.file.key = *key;
    return line.mode = SPLINE_HITS_RECORD;
}

// Everything the stored answers have changed in the model goes back, the last change first.
static bool give_up(const char *reason)
{
    while (line.undone) {
        --line.undone;
        line.host->write(line.undo[line.undone].address, &line.undo[line.undone].value, line.undo[line.undone].bytes);
    }
    line.mode = SPLINE_HITS_FAILED;
    line.reason = reason;
    return true;
}

static bool change(uint32_t address, uint32_t value, uint32_t bytes)
{
    uint32_t before = 0;
    if (line.undone == UNDO_MAX || !line.host->read(address, &before, bytes)) return false;
    if (before == value) return true;
    line.undo[line.undone].address = address;
    line.undo[line.undone].value = before;
    line.undo[line.undone++].bytes = bytes;
    return line.host->write(address, &value, bytes);
}

typedef struct { uint32_t cursor; float per_point; uint32_t root, pieces; } SampleCall;

// The number of the point (0x44e620) and the place in the table. The game calculates with 53 bits and cuts off (0x49ed20).
static bool place(const SampleCall *call, uint32_t *point, uint32_t *index)
{
    uint32_t cursor[12], nodes;
    if (!line.host->read(call->cursor, cursor, sizeof(cursor))) return false;
    *point = cursor[CURSOR_NODE / 4];
    if (cursor[CURSOR_BRANCH / 4]) {
        int16_t number;
        if (!line.host->read(cursor[CURSOR_LINE / 4] + LINE_NODES, &nodes, sizeof(nodes))
            || !line.host->read(nodes + NODE_BYTES * *point + 2 * cursor[CURSOR_BRANCH / 4] + NODE_POINTS, &number, sizeof(number)))
            return false;
        *point = (uint32_t)(int32_t)number;
    }
    float part;
    memcpy(&part, &cursor[CURSOR_PART / 4], sizeof(part));
    const double at = ((double)(int32_t)*point + part) * call->per_point;
    if (!(at >= 0 && at < HIT_TABLE_WORDS)) return false;
    *index = (uint32_t)at;
    return true;
}

static bool piece(const SampleCall *call, uint32_t point, uint16_t *number)
{
    return line.host->read(call->pieces + 2 * point, number, sizeof(*number));
}

// What 0x47ea20 does with the mesh: the table, the first place that hit it, and a mark if the line crosses it a second time elsewhere.
static bool enter(const SampleCall *call, uint32_t point, uint32_t index, uint32_t mesh)
{
    static const uint32_t one_side = 0;
    if (!line.host->write(HIT_TABLE + 4 * index, &mesh, sizeof(mesh)) || !line.host->write(BOTH_SIDES, &one_side, sizeof(one_side)))
        return false;
    if (!mesh) return true;
    int16_t first;
    if (!line.host->read(mesh + MESH_FIRST, &first, sizeof(first))) return false;
    if (!first) return change(mesh + MESH_FIRST, (uint16_t)index, 2);
    const double earlier = (double)first / call->per_point;
    uint16_t own, other;
    if (!(earlier > -1 && earlier < HIT_TABLE_WORDS) || !piece(call, point, &own) || !piece(call, (uint32_t)earlier, &other)) return false;
    if (own == other) return true;
    uint32_t behavior;
    if (!line.host->read(mesh + MESH_BEHAVIOR, &behavior, sizeof(behavior))) return false;
    if (!behavior) return change(mesh + MESH_BEHAVIOR, SHARED_BEHAVIOR, 4);
    uint8_t flags;
    return line.host->read(behavior, &flags, sizeof(flags)) && change(behavior, flags | CROSSED_TWICE, 1);
}

bool spline_hits_sample(uint32_t esp)
{
    if (line.mode == SPLINE_HITS_OFF) return false;
    if (line.mode == SPLINE_HITS_FAILED) return true;  // the whole function runs again, the rest of this run counts for nothing
    SampleCall call;
    uint32_t point, index;
    const bool placed = line.host->read(esp + 4, &call, sizeof(call)) && place(&call, &point, &index) && call.root == line.root;
    if (line.mode == SPLINE_HITS_RECORD) {
        line.storable &= placed;
        line.index = placed ? index : 0;
        return false;
    }
    if (!placed || line.calls >= line.file.count) return give_up("place");
    const uint32_t hit = line.file.hits[line.calls], mesh = hit ? line.root + hit : 0;
    if (line.calls % SPLINE_HITS_CHECK_EVERY == line.phase) {
        uint32_t real;
        if (!line.host->ray(call.cursor, call.root, &real)) return give_up("ray");
        ++line.checked;
        if (real != mesh) return give_up("hit");
    }
    ++line.calls;
    return enter(&call, point, index, mesh) || give_up("memory");
}

void spline_hits_ran(void)
{
    if (line.mode != SPLINE_HITS_RECORD) return;
    uint32_t mesh = 0;
    line.storable = line.storable && line.calls < SPLINE_HITS_MAX && line.host->read(HIT_TABLE + 4 * line.index, &mesh, sizeof(mesh))
        && mesh != line.root;
    if (line.storable) line.file.hits[line.calls] = mesh ? mesh - line.root : 0;
    ++line.calls;
}

SplineHitsMode spline_hits_end(bool done, const SplineHitsFile **file, size_t *bytes)
{
    if (file) *file = NULL;
    if (line.mode == SPLINE_HITS_STORED && !line.calls) line.mode = SPLINE_HITS_OFF;  // the emulator ran the function
    if (line.mode == SPLINE_HITS_STORED && line.calls != line.file.count) give_up("count");
    const SplineHitsMode mode = line.mode;
    line.mode = SPLINE_HITS_OFF;
    if (mode == SPLINE_HITS_RECORD && done && line.storable && line.calls && file) {
        line.file.count = line.calls;
        line.file.checksum = checksum(&line.file);
        *file = &line.file;
        *bytes = offsetof(SplineHitsFile, hits) + line.calls * sizeof(line.file.hits[0]);
    }
    return mode;
}

unsigned spline_hits_checked(void) { return line.checked; }
unsigned spline_hits_calls(void) { return line.calls; }
const char *spline_hits_reason(void) { return line.reason ? line.reason : ""; }

#ifdef __vita__
#include "race_drive.h"
#include "race_native.h"
#include "race_tick.h"
#include "race_tick_cpu.h"

#include <inttypes.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <stdlib.h>

#define COURSE_HITS_DIRECTORY "ux0:/data/SW_RACER/course-cache"
enum {
    COURSES = 0x4bfee8, COURSE_COUNT = 25, COURSE_BYTES = 12, PARTS_ALL = 0x50c5dc, PARTS_ANY = 0x4c177c,
    MODEL_BEGIN = 0xe9822c, MODEL_END = 0xe6b164, MODEL_MOVED = 0xe6b180, MODEL_MOVED_BYTES = 0x25800,
    LINE_MATRIX = 0x44ed80, RAY = 0x444e40, RAY_LENGTH = 0x459c4000, RAY_DOWN = 0xbf800000, RAY_UP = 0x3f800000,
};
extern uint16_t race_native_x87_sticky, race_native_x87_control;

static FILE *report;
static bool enabled, broken;  // broken: a stored answer was wrong in this session
static uint32_t model_id, model_root;
static uint64_t model_hash, model_us, prepare_us;
static char path[96];
static void (*original)(void *cpu);
static CPU *caller;
static uint32_t buffer[1024];
static SplineHitsFile stored;

void spline_hits_open(FILE *log)
{
    report = log;
    enabled = sceIoRemove("ux0:/data/SW_RACER/course-hits-off.txt") < 0;
    fprintf(log, "course_hits=%s\n", enabled ? "kept" : "off");
}

void spline_hits_model_loaded(uc_engine *uc, uint32_t id, uint32_t header)
{
    uint32_t begin, end, root;
    if (!enabled || broken || !header) return;
    unsigned course = 0;
    for (uint32_t model; course < COURSE_COUNT; ++course)
        if (uc_mem_read(uc, COURSES + COURSE_BYTES * course, &model, sizeof(model)) == UC_ERR_OK && model == id) break;
    if (course == COURSE_COUNT) return;
    model_root = 0;
    const uint64_t began = sceKernelGetSystemTimeWide();
    if (uc_mem_read(uc, MODEL_BEGIN, &begin, sizeof(begin)) != UC_ERR_OK || uc_mem_read(uc, MODEL_END, &end, sizeof(end)) != UC_ERR_OK
        || uc_mem_read(uc, header, &root, sizeof(root)) != UC_ERR_OK) return;
    begin = (begin + 7) & ~7u;  // as 0x4488e5
    const uint32_t words = (end - begin) / 4;
    if (end <= begin || words > MODEL_MOVED_BYTES * 8 || root <= begin || root >= end) return;
    uint64_t hash = spline_hits_mix(0xcbf29ce484222325ull, &words, sizeof(words));
    for (uint32_t done = 0; done < words;) {
        const unsigned count = words - done < sizeof(buffer) / 4 ? words - done : sizeof(buffer) / 4;
        uint32_t moved[sizeof(buffer) / 4 / 32];
        if (uc_mem_read(uc, begin + 4 * done, buffer, count * 4) != UC_ERR_OK
            || uc_mem_read(uc, MODEL_MOVED + done / 8, moved, sizeof(moved)) != UC_ERR_OK) return;
        hash = spline_hits_model_part(hash, buffer, count, moved, begin, end);
        done += count;
    }
    model_id = id;
    model_root = root;
    model_hash = hash;
    model_us = sceKernelGetSystemTimeWide() - began;
}

static bool mix_guest(uc_engine *uc, uint64_t *hash, uint32_t from, uint32_t bytes)
{
    while (bytes) {
        const uint32_t part = bytes < sizeof(buffer) ? bytes : sizeof(buffer);
        if (uc_mem_read(uc, from, buffer, part) != UC_ERR_OK) return false;
        *hash = spline_hits_mix(*hash, buffer, part);
        from += part;
        bytes -= part;
    }
    return true;
}

// The code the answers come from: the course line, the rays with their matrices and vectors, the tree of the model, and its loader. Behind
// it their constants.
static bool key_of(uc_engine *uc, uint32_t spline, SplineHitsKey *key)
{
    static const uint32_t code[][2] = {{0x47e880, 0x47f800}, {0x441010, 0x445680}, {0x44e5e0, 0x44f000}, {0x42f8c0, 0x431ba0},
        {0x480670, 0x480920}, {0x49ed20, 0x49ed60}, {0x4485d0, 0x448bd0},
        {0x4ac670, 0x4ac6b0}, {0x4aca50, 0x4aca88}, {0x4acca8, 0x4acccc}, {0x4adf38, 0x4adf68}, {0x4c3c38, 0x4c3d38}};
    uint32_t head[4];
    *key = (SplineHitsKey){.model_id = model_id, .code = 0xcbf29ce484222325ull, .model = model_hash, .line = 0xcbf29ce484222325ull};
    for (unsigned i = 0; i < sizeof(code) / sizeof(code[0]); ++i)
        if (!mix_guest(uc, &key->code, code[i][0], code[i][1] - code[i][0])) return false;
    if (uc_mem_read(uc, PARTS_ALL, &key->all, sizeof(key->all)) != UC_ERR_OK
        || uc_mem_read(uc, PARTS_ANY, &key->any, sizeof(key->any)) != UC_ERR_OK
        || uc_mem_read(uc, spline, head, sizeof(head)) != UC_ERR_OK || head[1] > 1024) return false;
    key->line = spline_hits_mix(key->line, head, 12);  // without the pointer to the nodes
    return mix_guest(uc, &key->line, head[3], NODE_BYTES * head[1]);
}

static bool guest_read(uint32_t address, void *out, size_t bytes)
{
    race_tick_read(address, out, bytes);
    return true;
}

static bool guest_write(uint32_t address, const void *in, size_t bytes)
{
    race_tick_write(address, in, bytes);
    return true;
}

static bool call_guest(CPU *g, uint32_t function, uint32_t first, uint32_t second)
{
    const uint32_t frame[] = {0x47ea56, first, second};  // where it returns to is not looked at
    g->esp -= sizeof(frame);
    race_tick_write(g->esp, frame, sizeof(frame));
    return race_native_call(g, function, &race_native_x87_sticky, &race_native_x87_control) == RACE_NATIVE_RETURNED;
}

// 0x47ea31 to 0x47eab2: down from the course line, and up if there is nothing below. Nothing later reads what the ray leaves behind.
static bool real_ray(uint32_t cursor, uint32_t root, uint32_t *mesh)
{
    CPU *const g = caller;
    const CPU before = *g;
    const uint16_t sticky = race_native_x87_sticky;
    const uint32_t matrix = (g->esp - 0x100) & ~15u, ray = matrix - 0x20;
    uint32_t both = 1, line_of_sight[7] = {0, 0, 0, 0, 0, RAY_DOWN, RAY_LENGTH};
    g->esp = ray;
    bool done = call_guest(g, LINE_MATRIX, cursor, matrix);
    race_tick_read(matrix + 0x30, line_of_sight, 12);
    race_tick_write(BOTH_SIDES, &both, sizeof(both));
    for (unsigned way = 0; done && way < 2; ++way) {
        line_of_sight[5] = way ? RAY_UP : RAY_DOWN;
        race_tick_write(ray, line_of_sight, sizeof(line_of_sight));
        g->esp = ray;
        done = call_guest(g, RAY, root, ray);
        *mesh = g->eax;
        if (*mesh) break;
    }
    both = 0;
    race_tick_write(BOTH_SIDES, &both, sizeof(both));
    *g = before;
    race_native_x87_sticky = sticky;
    return done;
}

// 11.82: a file of 5 KB took up to 2.4 s when the card was busy (Sunken City, 11.76), and the loading waited for it. Now the answers stay
// in memory until the player is back in a menu for a second, and a thread of low priority writes them. Until then a restart of the same
// course takes them from memory. If the game is closed before, the next session calculates them once more.
enum { STORES = 4, MENU_PICTURES = 60, WRITER_PRIORITY = 0x10000110, WRITER_STACK = 16 * 1024, STEPS = 5 };
enum { WRITER_LIMIT_US = 10000000 };
typedef enum { STORE_FREE, STORE_WAITS, STORE_RUNS, STORE_DONE } StoreState;
typedef struct {
    atomic_int state;  // WAITS to RUNS by the game thread, then the writer owns it until DONE
    bool saved;
    uint32_t model;
    size_t bytes;
    char path[sizeof(path)];
    SplineHitsFile *file;
    uint64_t us[STEPS];  // open, write, close, remove, rename
} CourseStore;
static CourseStore stores[STORES];
static SceUID writer = -1;
static unsigned waiting, menu_pictures;

static uint64_t step(uint64_t *since)
{
    const uint64_t now = sceKernelGetSystemTimeWide(), took = now - *since;
    *since = now;
    return took;
}

// A name of its own first: a loss of power leaves no half file.
static bool store(CourseStore *s)
{
    char temporary[sizeof(s->path) + 4];
    uint64_t clock = sceKernelGetSystemTimeWide();
    snprintf(temporary, sizeof(temporary), "%s.neu", s->path);
    SceUID out = sceIoOpen(temporary, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (out < 0) {
        sceIoMkdir(COURSE_HITS_DIRECTORY, 0777);
        out = sceIoOpen(temporary, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    }
    s->us[0] = step(&clock);
    if (out < 0) return false;
    const bool written = sceIoWrite(out, s->file, s->bytes) == (int)s->bytes;
    s->us[1] = step(&clock);
    const bool closed = sceIoClose(out) >= 0;
    s->us[2] = step(&clock);
    if (written && closed) {
        sceIoRemove(s->path);
        s->us[3] = step(&clock);
        const bool renamed = sceIoRename(temporary, s->path) >= 0;
        s->us[4] = step(&clock);
        if (renamed) return true;
    }
    sceIoRemove(temporary);
    return false;
}

static int write_stores(SceSize size, void *unused)
{
    (void)size;
    (void)unused;
    for (unsigned i = 0; i < STORES; ++i) {
        if (atomic_load_explicit(&stores[i].state, memory_order_acquire) != STORE_RUNS) continue;
        stores[i].saved = store(&stores[i]);
        atomic_store_explicit(&stores[i].state, STORE_DONE, memory_order_release);
    }
    return 0;
}

static CourseStore *store_of(const char *name)
{
    for (unsigned i = 0; i < STORES; ++i)
        if (atomic_load_explicit(&stores[i].state, memory_order_acquire) != STORE_FREE && !strcmp(stores[i].path, name)) return &stores[i];
    return NULL;
}

static void forget(CourseStore *s)
{
    free(s->file);
    s->file = NULL;
    atomic_store_explicit(&s->state, STORE_FREE, memory_order_relaxed);
    --waiting;
}

// Reports what the writer has finished. wait: until it is at its end.
static void collect_stores(bool wait)
{
    bool runs = false;
    for (unsigned i = 0; i < STORES; ++i) runs |= atomic_load_explicit(&stores[i].state, memory_order_acquire) == STORE_RUNS;
    if (writer >= 0 && (wait || !runs)) {
        SceUInt limit = WRITER_LIMIT_US;
        if (sceKernelWaitThreadEnd(writer, NULL, &limit) < 0) return;  // the card hangs: leave everything to the writer
        sceKernelDeleteThread(writer);
        writer = -1;
    }
    for (unsigned i = 0; i < STORES; ++i) {
        CourseStore *const s = &stores[i];
        if (atomic_load_explicit(&s->state, memory_order_acquire) != STORE_DONE) continue;
        fprintf(report, "course_hits_store model=%" PRIu32 " saved=%u bytes=%u open_us=%" PRIu64 " write_us=%" PRIu64 " close_us=%" PRIu64
            " remove_us=%" PRIu64 " rename_us=%" PRIu64 "\n", s->model, s->saved, (unsigned)s->bytes, s->us[0], s->us[1], s->us[2],
            s->us[3], s->us[4]);
        forget(s);
    }
}

static void write_waiting(bool here)
{
    bool some = false;
    for (unsigned i = 0; i < STORES; ++i) {
        if (atomic_load_explicit(&stores[i].state, memory_order_relaxed) != STORE_WAITS) continue;
        atomic_store_explicit(&stores[i].state, STORE_RUNS, memory_order_release);
        some = true;
    }
    if (!some) return;
    if (!here) {
        writer = sceKernelCreateThread("RacerCourseSave", write_stores, WRITER_PRIORITY, WRITER_STACK, 0,
            SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT, NULL);
        if (writer >= 0 && sceKernelStartThread(writer, 0, NULL) >= 0) return;
        if (writer >= 0) sceKernelDeleteThread(writer);
        writer = -1;
    }
    write_stores(0, NULL);
}

void spline_hits_picture(bool race)
{
    menu_pictures = race ? 0 : menu_pictures + 1;
    if (!waiting || menu_pictures < MENU_PICTURES) return;
    collect_stores(false);
    if (writer < 0) write_waiting(false);
}

void spline_hits_close(void)
{
    if (!waiting) return;
    collect_stores(true);
    write_waiting(true);
    collect_stores(true);
}

// False: no place or no memory. Then the next load calculates again.
static bool keep_for_later(const SplineHitsFile *file, size_t bytes)
{
    CourseStore *s = store_of(path);
    if (s && atomic_load_explicit(&s->state, memory_order_acquire) != STORE_WAITS) return false;  // being written at this moment
    if (s) forget(s);
    for (unsigned i = 0; !s && i < STORES; ++i)
        if (atomic_load_explicit(&stores[i].state, memory_order_relaxed) == STORE_FREE) s = &stores[i];
    SplineHitsFile *const copy = s ? malloc(bytes) : NULL;
    if (!copy) return false;
    memcpy(copy, file, bytes);
    s->file = copy;
    s->bytes = bytes;
    s->model = model_id;
    s->saved = false;
    memset(s->us, 0, sizeof(s->us));
    memcpy(s->path, path, sizeof(s->path));
    atomic_store_explicit(&s->state, STORE_WAITS, memory_order_relaxed);
    ++waiting;
    return true;
}

void spline_hits_start(uc_engine *uc, uint32_t stack)
{
    static const SplineHitsHost host = {guest_read, guest_write, real_ray};
    uint32_t args[2];
    SplineHitsKey key;
    line.mode = SPLINE_HITS_OFF;
    path[0] = 0;
    if (!enabled || broken || !model_root) return;
    const uint64_t began = sceKernelGetSystemTimeWide();
    if (uc_mem_read(uc, stack + 4, args, sizeof(args)) != UC_ERR_OK || !args[0] || args[1] != model_root || !key_of(uc, args[0], &key)) {
        fprintf(report, "course_hits_skipped model=%" PRIu32 " root=%08" PRIx32 "\n", model_id, model_root);
        return;
    }
    snprintf(path, sizeof(path), COURSE_HITS_DIRECTORY "/line-%03" PRIu32 ".bin", model_id);
    int bytes = -1;
    const CourseStore *const kept = store_of(path);
    const SceUID file = kept ? -1 : sceIoOpen(path, SCE_O_RDONLY, 0);
    if (kept) {  // not on the card yet; the writer only reads it as well
        bytes = (int)kept->bytes;
        memcpy(&stored, kept->file, kept->bytes);
    } else if (file >= 0) {
        bytes = sceIoRead(file, &stored, sizeof(stored));
        sceIoClose(file);
    }
    spline_hits_begin(&host, &key, args[1], !kept && file < 0 ? NULL : &stored, bytes < 0 ? 0 : (size_t)bytes,
        (unsigned)(began / 1000 % SPLINE_HITS_CHECK_EVERY));
    prepare_us = sceKernelGetSystemTimeWide() - began;
}

static void run_sample(void *cpu)
{
    CPU *const g = cpu;
    caller = g;
    if (spline_hits_sample(g->esp)) {
        g->esp += 4;
        return;
    }
    original(cpu);
    spline_hits_ran();
}

void (*spline_hits_translation(void (*run)(void *cpu)))(void *cpu)
{
    if (line.mode == SPLINE_HITS_OFF) return run;
    original = run;
    return run_sample;
}

bool spline_hits_finish(bool done)
{
    if (!path[0]) return false;
    static const char *const states[] = {"off", "calculated", "stored", "failed"};
    const SplineHitsFile *file = NULL;
    size_t bytes = 0;
    const SplineHitsMode mode = spline_hits_end(done, &file, &bytes);
    const bool kept = file && keep_for_later(file, bytes);
    fprintf(report, "course_hits load=%u model=%" PRIu32 " state=%s reason=%s rays=%u checked=%u stored=%u bytes=%u model_us=%" PRIu64
        " prepare_us=%" PRIu64 "\n", race_drive_load_count(), model_id, states[mode], spline_hits_reason(),
        spline_hits_calls(), spline_hits_checked(), kept, (unsigned)bytes, model_us, prepare_us);
    if (mode == SPLINE_HITS_STORED || mode == SPLINE_HITS_FAILED)
        fprintf(report, "course_hits_verify=%s load=%u rays=%u\n", mode == SPLINE_HITS_STORED ? "PASS" : "FAIL", race_drive_load_count(),
            spline_hits_checked());
    if (mode == SPLINE_HITS_FAILED) {
        broken = true;
        CourseStore *const wrong = store_of(path);
        if (wrong && atomic_load_explicit(&wrong->state, memory_order_acquire) == STORE_WAITS) forget(wrong);
        else if (wrong) collect_stores(true);
        sceIoRemove(path);
    }
    path[0] = 0;
    model_root = 0;
    return done && mode == SPLINE_HITS_FAILED;
}
#endif
