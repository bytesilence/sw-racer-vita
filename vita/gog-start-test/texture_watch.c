#include "texture_watch.h"

#include <inttypes.h>
#include <string.h>

enum {
    MATERIAL_FORMAT = 0x7c, MATERIAL_TEXTURE = 0x90,  // RdMaterial
    TEXTURE_HEIGHT = 0x08, TEXTURE_BITS = 0x54, TEXTURE_ALPHA = 0x64, TEXTURE_SOURCE = 0x7c,
    TEXTURE_CACHED = 0x80,  // tSystemTexture, 0x84 its size in bytes
    CACHE_COUNT = 0x52e62c, CACHE_DEVICE = 0x52e618, DEVICE_TOTAL = 0x134,  // 0x138: what is left of it
};

typedef struct {
    TextureWatchMoment at;
    uint32_t material, texture, format, width, height, bits, alpha, bytes, load_us;
    uint32_t source, live;  // the picture the game loads from, 0: it never can; not 0: loaded for CPU1, CPU2 read an old value
    int32_t id;  // number of the texture in the game's texture file, -1: not one of a model
    unsigned faces, after;  // after: pictures shown until it was loaded
    bool open;
} Record;

typedef struct {
    unsigned textures, resident;
    uint32_t bytes, resident_bytes;
} Census;

typedef struct {
    unsigned load, count[3], released[3], edited[3], cold[3];  // by phase: textures loaded, given back, changed, pictures without one
    uint32_t us[3], longest[3], bytes[3];
    uint32_t cache_total, cache_least;  // what the game may use for textures, and the least it had left
    unsigned cache_most;
    Census first, last;  // before the first picture of the race; after it, also at a pause
    bool started, racing;
} Course;

static struct {
    TextureWatchRead read;
    TextureWatchMoment (*now)(void);
    struct { uint32_t material, texture; unsigned faces; } pending[TEXTURE_WATCH_PENDING];
    unsigned pending_count, pending_dropped;
    struct { uint32_t object, us; } loads[TEXTURE_WATCH_LOADS];
    unsigned load_next, record_count, record_dropped, open_count, course_count;
    Record records[TEXTURE_WATCH_RECORDS];
    Course courses[TEXTURE_WATCH_COURSES];
} watch;

static uint32_t word(uint32_t address)
{
    const uint32_t *const value = address && watch.read ? watch.read(address, sizeof(*value)) : NULL;
    return value ? *value : 0;
}

static Course *course(unsigned load)
{
    if (watch.course_count && watch.courses[watch.course_count - 1].load == load) return &watch.courses[watch.course_count - 1];
    if (watch.course_count == TEXTURE_WATCH_COURSES) {
        // The sessions of a test are shorter than this. In a long one the last courses count.
        memmove(watch.courses, watch.courses + 1, (TEXTURE_WATCH_COURSES - 1) * sizeof(*watch.courses));
        --watch.course_count;
    }
    Course *const next = &watch.courses[watch.course_count++];
    *next = (Course){.load = load, .cache_least = UINT32_MAX};
    return next;
}

// The textures of all models the game has in memory now: course, pods, effects.
static Census census(void)
{
    Census sum = {0};
    const uint32_t *const table = watch.read ? watch.read(TEXTURE_WATCH_TABLE, TEXTURE_WATCH_TABLE_COUNT * sizeof(*table)) : NULL;
    for (unsigned i = 0; table && i < TEXTURE_WATCH_TABLE_COUNT; ++i) {
        const uint32_t material = table[i] ? word(table[i]) : 0, texture = material ? word(material + MATERIAL_TEXTURE) : 0;
        const uint32_t *const cached = texture ? watch.read(texture + TEXTURE_CACHED, 2 * sizeof(*cached)) : NULL;
        if (!cached) continue;
        ++sum.textures;
        sum.bytes += cached[1];
        sum.resident += cached[0] != 0;
        sum.resident_bytes += cached[0] ? cached[1] : 0;
    }
    return sum;
}

static void note_cache(Course *current)
{
    const uint32_t device = word(CACHE_DEVICE);
    const uint32_t *const memory = device && watch.read ? watch.read(device + DEVICE_TOTAL, 2 * sizeof(*memory)) : NULL;
    if (!memory) return;
    current->cache_total = memory[0];
    if (memory[1] < current->cache_least) current->cache_least = memory[1];
    const uint32_t count = word(CACHE_COUNT);
    if (count > current->cache_most) current->cache_most = count;
}

void texture_watch_open(TextureWatchRead read, TextureWatchMoment (*now)(void))
{
    memset(&watch, 0, sizeof(watch));
    watch.read = read;
    watch.now = now;
}

void texture_watch_missing(uint32_t material, uint32_t texture)
{
    if (!watch.now) return;
    for (unsigned i = 0; i < watch.pending_count; ++i) {
        if (watch.pending[i].material != material) continue;
        ++watch.pending[i].faces;
        return;
    }
    if (watch.pending_count == TEXTURE_WATCH_PENDING) {
        ++watch.pending_dropped;
        return;
    }
    watch.pending[watch.pending_count].material = material;
    watch.pending[watch.pending_count].texture = texture;
    watch.pending[watch.pending_count++].faces = 1;
}

void texture_watch_collect(void)
{
    if (!watch.pending_count || !watch.now) return;
    const TextureWatchMoment now = watch.now();
    ++course(now.load)->cold[now.phase];
    watch.record_dropped += watch.pending_dropped;
    const uint32_t *const table = now.phase == TEXTURE_WATCH_MENU || !watch.read ? NULL
        : watch.read(TEXTURE_WATCH_TABLE, TEXTURE_WATCH_TABLE_COUNT * sizeof(*table));
    // The pictures of the menus only count: a new page always has new textures.
    for (unsigned i = 0; now.phase != TEXTURE_WATCH_MENU && i < watch.pending_count; ++i) {
        if (watch.record_count == TEXTURE_WATCH_RECORDS) {
            ++watch.record_dropped;
            continue;
        }
        const uint32_t material = watch.pending[i].material, texture = watch.pending[i].texture;
        Record *const record = &watch.records[watch.record_count++];
        *record = (Record){.at = now, .material = material, .texture = texture, .faces = watch.pending[i].faces, .id = -1,
            .format = word(material + MATERIAL_FORMAT), .open = texture != 0};
        watch.open_count += record->open;
        if (texture) {
            const uint32_t *const size = watch.read ? watch.read(texture + TEXTURE_HEIGHT, 2 * sizeof(*size)) : NULL;
            record->height = size ? size[0] : 0;
            record->width = size ? size[1] : 0;
            record->bits = word(texture + TEXTURE_BITS);
            record->alpha = word(texture + TEXTURE_ALPHA);
            record->bytes = word(texture + TEXTURE_CACHED + 4);
            record->source = word(texture + TEXTURE_SOURCE);
            record->live = word(texture + TEXTURE_CACHED);
        }
        for (unsigned id = 0; table && id < TEXTURE_WATCH_TABLE_COUNT; ++id) {
            if (!table[id] || word(table[id]) != material) continue;
            record->id = (int32_t)id;
            break;
        }
    }
    watch.pending_count = watch.pending_dropped = 0;
}

void texture_watch_shown(void)
{
    if (!watch.now) return;
    const TextureWatchMoment now = watch.now();
    for (unsigned i = watch.record_count; watch.open_count && i--;) {
        Record *const record = &watch.records[i];
        if (!record->open) continue;
        const bool gone = record->at.load != now.load || now.phase == TEXTURE_WATCH_MENU;
        const uint32_t object = gone ? 0 : word(record->texture + TEXTURE_CACHED);
        record->after = gone ? 0 : record->after + 1;  // 0: never drawn again
        if (!object && !gone) continue;
        record->open = false;
        --watch.open_count;
        // The newest load first: the port gives the number of a texture again.
        for (unsigned k = 0; object && k < TEXTURE_WATCH_LOADS; ++k) {
            const unsigned at = (watch.load_next + TEXTURE_WATCH_LOADS - 1 - k) % TEXTURE_WATCH_LOADS;
            if (watch.loads[at].object != object) continue;
            record->load_us = watch.loads[at].us;
            break;
        }
    }
    const bool race = now.phase == TEXTURE_WATCH_RACE;
    Course *current = watch.course_count ? &watch.courses[watch.course_count - 1] : NULL;
    if (race) {
        if (!current || current->load != now.load) current = course(now.load);
        if (!current->started) {
            current->first = census();
            note_cache(current);
        }
        current->started = current->racing = true;
    } else if (current && current->racing) {
        current->last = census();
        current->racing = false;
    }
}

void texture_watch_loaded(uint32_t object, uint32_t us, uint32_t bytes)
{
    if (!watch.now) return;
    const TextureWatchMoment now = watch.now();
    watch.loads[watch.load_next].object = object;
    watch.loads[watch.load_next].us = us;
    watch.load_next = (watch.load_next + 1) % TEXTURE_WATCH_LOADS;
    Course *const current = course(now.load);
    ++current->count[now.phase];
    current->us[now.phase] += us;
    current->bytes[now.phase] += bytes;
    if (us > current->longest[now.phase]) current->longest[now.phase] = us;
    note_cache(current);
}

void texture_watch_released(void)
{
    if (!watch.now) return;
    const TextureWatchMoment now = watch.now();
    ++course(now.load)->released[now.phase];
}

void texture_watch_edited(void)
{
    if (!watch.now) return;
    const TextureWatchMoment now = watch.now();
    ++course(now.load)->edited[now.phase];
}

static void print_census(FILE *log, const char *name, const Census *sum)
{
    fprintf(log, " %s=%u/%u %s_bytes=%" PRIu32 "/%" PRIu32, name, sum->resident, sum->textures, name, sum->resident_bytes, sum->bytes);
}

void texture_watch_report(FILE *log)
{
    static const char *const phases[] = {"menu", "before_start", "race"};
    if (!watch.now) return;
    // A session that ends in the middle of a race.
    if (watch.course_count && watch.courses[watch.course_count - 1].racing) watch.courses[watch.course_count - 1].last = census();
    for (unsigned i = 0; i < watch.course_count; ++i) {
        const Course *const item = &watch.courses[i];
        fprintf(log, "texture_watch_course load=%u", item->load);
        for (unsigned phase = 0; phase < 3; ++phase)
            fprintf(log, " %s=%u,%" PRIu32 "us,max%" PRIu32 "us,%" PRIu32 "B,released%u,edited%u,cold%u", phases[phase],
                item->count[phase], item->us[phase], item->longest[phase], item->bytes[phase], item->released[phase],
                item->edited[phase], item->cold[phase]);
        print_census(log, "first", &item->first);
        print_census(log, "last", &item->last);
        fprintf(log, " left_race=%u cache_total=%" PRIu32 " cache_least=%" PRIu32 " cache_most=%u\n", item->started && !item->racing,
            item->cache_total, item->cache_least == UINT32_MAX ? 0 : item->cache_least, item->cache_most);
    }
    fprintf(log, "texture_watch records=%u dropped=%u\n", watch.record_count, watch.record_dropped);
    for (unsigned i = 0; i < watch.record_count; ++i) {
        const Record *const item = &watch.records[i];
        const TextureWatchMoment *const at = &item->at;
        fprintf(log, "texture_cold load=%u when=%s picture=%u lap=%d progress_bp=%u id=%" PRId32 " size=%" PRIu32 "x%" PRIu32
            " format=%" PRIu32 " bits=%" PRIu32 " alpha=%" PRIx32 " bytes=%" PRIu32 " faces=%u load_us=%" PRIu32 " after=%u source=%08"
            PRIx32 " live=%08" PRIx32 " material=%08" PRIx32 " texture=%08" PRIx32 "\n", at->load, phases[at->phase],
            at->picture, at->lap, at->progress_bp,
            item->id, item->width, item->height, item->format, item->bits, item->alpha, item->bytes, item->faces, item->load_us,
            item->after, item->source, item->live, item->material, item->texture);
    }
}
