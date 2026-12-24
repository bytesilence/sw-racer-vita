#include "pod_proximity_live.h"
#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <string.h>
#include <psp2/kernel/processmgr.h>
#include <unicorn/x86.h>

enum {
    PROXIMITY = 0x0046b430, PROXIMITY_CALLER = 0x0046cf8b, AFTER_SEARCH = 0x0046b471,
    EVENT_MANAGER_LIST = 0x004bfec0, POD_EVENT = 0x54657374, POD_STRIDE = 0x1f28,
    SPEED_LOSS = 0x150, STEERING = 0x1f0, PLAYER_LOCAL = 0x20, OBJECT_DISABLED = 0x100,
    GATE = 0x12018000, MODE = 0x12019000, PAGE = 4096, X87_COMPARE = 0x4500,
    MANAGER_LIMIT = 24, POD_LIMIT = 32, NEIGHBOR_LIMIT = 4, VERIFY_CALLS = 64, TIMING_INTERVAL = 16,
};

typedef struct {
    uint32_t event, flags;
    int32_t count;
    uint32_t stride, base;
} EventManager;

typedef struct {
    uint8_t header[6];
    uint16_t flags;
    uint8_t unused[0x48];
    float position[3];
    uint32_t position_padding, racer_flags;
} PodPosition;

typedef struct {
    uint8_t reserved[0x30];
    float forward[3];
    uint8_t to_position[0x14];
    float position[3];
    uint8_t to_gravity[0x138];
    float gravity[3];
    uint8_t to_steering[0x50];
    float steering;
} PodInput;

typedef struct {
    unsigned count;
    uint32_t closest;
    bool local;
    float squared_distance, delta[3];
} Neighbors;

typedef enum { EMPTY, NEAR, BLOCKING, PATH_COUNT } ProximityPath;

typedef struct {
    unsigned cases, changed;
    bool active, failed;
} ProximityCheck;

enum { NATIVE_CASES, ORIGINAL_CASES, NATIVE_TIME, ORIGINAL_TIME, TIMING_FIELDS };

static FILE *report;
static ClipImage image;
static uint32_t pod_address, entry_stack;
static float steering;
static uint16_t expected_status;
static uint8_t gate_mode;
static bool racing, measuring, search_matches, changes_steering;
static ProximityPath route, pending = PATH_COUNT;
static ProximityCheck checks[PATH_COUNT];
static Neighbors neighbors;
static uint64_t original_started, timings[PATH_COUNT][TIMING_FIELDS];
static unsigned sample_counter[PATH_COUNT], fallback, rejected;

_Static_assert(offsetof(PodPosition, flags) == 6 && offsetof(PodPosition, position) == 0x50
    && offsetof(PodPosition, racer_flags) == 0x60,
    "GOG nearby racer record");
_Static_assert(offsetof(PodInput, position) == 0x50 && offsetof(PodInput, gravity) == 0x194
    && offsetof(PodInput, steering) == STEERING, "GOG player racer record");

static bool valid_vector(const float v[3])
{
    return fabsf(v[0]) <= 0x1p24f && fabsf(v[1]) <= 0x1p24f && fabsf(v[2]) <= 0x1p24f;
}

static bool read_guest(uc_engine *uc, uint32_t addr, void *value, size_t size)
{
    return addr && (uint64_t)addr + size <= UINT64_C(0x100000000) && clip_read_guest(uc, &image, addr, value, size);
}

static uint16_t compare(double value, double other)
{
    return value < other ? 0x0100 : value == other ? 0x4000 : 0;
}

static bool reject(unsigned reason, const char *name, uint32_t first, uint32_t second, uint32_t third)
{
    if (!(rejected & (1u << reason))) {
        rejected |= 1u << reason;
        fprintf(report, "pod_proximity_skip=%s a=%08" PRIx32 " b=%08" PRIx32 " c=%08" PRIx32 "\n",
            name, first, second, third);
        fflush(report);
    }
    return false;
}

static void consider_neighbor(const PodInput *pod, const PodPosition *candidate, uint32_t address, uint16_t *status)
{
    // The GOG distance calculation rounds Y and Z on different sides of their multiplications.
    const double x = (double)candidate->position[0] - pod->position[0];
    const double y = (double)candidate->position[1] - pod->position[1];
    const float y_stored = (float)y;
    const float z = (float)((double)candidate->position[2] - pod->position[2]);
    const double distance = (x * x + y * y_stored) + (double)z * z;
    *status = compare(distance, 2500);
    if (distance >= 2500) {
        return;
    }
    // The caller uses only the first result and whether exactly one pod was in range.
    // On equal distance the guest inserts the newer pod before the older pod.
    if (neighbors.count == 0 || distance <= neighbors.squared_distance) {
        neighbors.closest = address;
        neighbors.local = (candidate->racer_flags & PLAYER_LOCAL) != 0;
        neighbors.squared_distance = (float)distance;
        neighbors.delta[0] = (float)x;
        neighbors.delta[1] = y_stored;
        neighbors.delta[2] = z;
    }
    neighbors.count += neighbors.count < NEIGHBOR_LIMIT;
}

static bool find_neighbors(uc_engine *uc, const PodInput *pod, uint16_t *status)
{
    uint32_t list;
    if (!read_guest(uc, EVENT_MANAGER_LIST, &list, sizeof(list))
        || !list || (list & 3) || list > UINT32_MAX - MANAGER_LIMIT * sizeof(uint32_t)) {
        return false;
    }
    neighbors = (Neighbors){0};
    unsigned pods = 0;
    for (unsigned i = 0; i < MANAGER_LIMIT; ++i) {
        uint32_t address;
        if (!read_guest(uc, list + i * sizeof(address), &address, sizeof(address))) {
            return false;
        }
        if (address == 0) {
            return true;
        }
        EventManager manager;
        if (!read_guest(uc, address, &manager, sizeof(manager))) {
            return false;
        }
        if (manager.event != POD_EVENT || !(manager.flags & 1) || manager.count <= 0) {
            continue;
        }
        if (manager.stride != POD_STRIDE || (unsigned)manager.count > POD_LIMIT - pods
            || !manager.base || (manager.base & 3)
            || (uint64_t)manager.base + (unsigned)manager.count * manager.stride > UINT64_C(0x100000000)) {
            return reject(0, "manager", manager.stride, manager.count, manager.base);
        }
        pods += manager.count;
        for (int j = 0; j < manager.count; ++j) {
            const uint32_t racer = manager.base + j * manager.stride;
            if (racer == pod_address) {
                continue;
            }
            PodPosition snapshot;
            if (!read_guest(uc, racer, &snapshot, sizeof(snapshot))) {
                return false;
            }
            if (snapshot.flags & OBJECT_DISABLED) {
                continue;
            }
            if (!valid_vector(snapshot.position)) {
                return reject(1, "neighbor_position", racer, 0, 0);
            }
            consider_neighbor(pod, &snapshot, racer, status);
        }
    }
    return false;
}

static ProximityPath apply_force(const PodInput *pod, uint16_t *status)
{
    if (!neighbors.count) {
        return EMPTY;
    }
    const float *f = pod->forward, *d = neighbors.delta, *g = pod->gravity;
    const float cross_x = (float)((double)f[1] * d[2] - (double)f[2] * d[1]);
    const float cross_y = (float)((double)f[2] * d[0] - (double)f[0] * d[2]);
    const float cross_z = (float)((double)f[0] * d[1] - (double)f[1] * d[0]);
    const float side = (float)(((double)g[0] * cross_x + (double)g[2] * cross_z) + (double)g[1] * cross_y);
    const double dot = ((double)f[0] * d[0] + (double)f[2] * d[2]) + (double)f[1] * d[1];
    const bool blocker = neighbors.count == 1 && neighbors.local && dot < 0;
    const float distance = (float)sqrt((double)neighbors.squared_distance);
    const double closeness = (50.0 - distance) * (double)0.2f;
    const float stored_closeness = (float)closeness;
    const double force = ((closeness * stored_closeness) * (double)0.1f) * 8.0;
    const double signed_force = blocker ? -force : force;
    *status = compare(side, 0);
    if (side > 0) {
        steering = (float)(pod->steering + signed_force);
    } else if (side < 0) {
        steering = (float)(pod->steering - signed_force);
    }
    return blocker ? BLOCKING : NEAR;
}

static bool prepare(uc_engine *uc)
{
    uint32_t call[2] = {0}, esi = 0;
    uint16_t status = 0, control = 0, tags = 0;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_ESI, UC_X86_REG_FPSW, UC_X86_REG_FPCW, UC_X86_REG_FPTAG};
    void *values[] = {&entry_stack, &esi, &status, &control, &tags};
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || (status & 0x3800) || tags != 0xffff || (fpscr & 0x00c00000)) {
        return reject(2, "arithmetic_state", ((uint32_t)control << 16) | status, tags, fpscr);
    }
    if (!read_guest(uc, entry_stack, call, sizeof(call)) || call[0] != PROXIMITY_CALLER || call[1] != esi
        || (esi & 3) || esi > UINT32_MAX - sizeof(PodInput)) {
        return reject(3, "caller", call[0], call[1], esi);
    }
    pod_address = esi;
    PodInput pod;
    uint16_t compare_bits = status & X87_COMPARE;
    if (!read_guest(uc, pod_address, &pod, sizeof(pod))
        || !valid_vector(pod.position) || !valid_vector(pod.gravity) || !valid_vector(pod.forward)
        || !(fabsf(pod.steering) <= 0x1p24f)) {
        return reject(4, "pod_values", pod_address, 0, 0);
    }
    if (!find_neighbors(uc, &pod, &compare_bits)) {
        return reject(5, "neighbor_list", pod_address, 0, 0);
    }
    steering = pod.steering;
    route = apply_force(&pod, &compare_bits);
    changes_steering = memcmp(&pod.steering, &steering, sizeof(steering)) != 0;
    expected_status = (status & ~X87_COMPARE) | compare_bits;
    return !checks[route].failed;
}

static void stop_on_error(uc_engine *uc, const char *message)
{
    fprintf(report, "pod_proximity_error=%s\n", message);
    fflush(report);
    uc_emu_stop(uc);
}

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    const uint64_t started = measuring ? sceKernelGetProcessTimeWide() : 0;
    pending = PATH_COUNT;
    original_started = 0;
    search_matches = false;
    const bool usable = racing && prepare(uc);
    const bool active = usable && checks[route].active;
    const bool sample_original = active && measuring && (++sample_counter[route] % TIMING_INTERVAL == 0);
    const uint8_t use_native = active && !sample_original;
    if (use_native != gate_mode && uc_mem_write(uc, MODE, &use_native, sizeof(use_native)) != UC_ERR_OK) {
        stop_on_error(uc, "gate_write");
        return;
    }
    gate_mode = use_native;
    if (!use_native) {
        fallback += !sample_original;
        if (sample_original) {
            original_started = sceKernelGetProcessTimeWide();
        } else if (usable) {
            pending = route;
        }
        return;
    }
    const uint32_t zero = 0;
    if (uc_reg_write(uc, UC_X86_REG_FPSW, &expected_status) != UC_ERR_OK
        || uc_mem_write(uc, pod_address + SPEED_LOSS, &zero, sizeof(zero)) != UC_ERR_OK
        || (changes_steering && uc_mem_write(uc, pod_address + STEERING, &steering, sizeof(steering)) != UC_ERR_OK)) {
        stop_on_error(uc, "state_write");
        return;
    }
    timings[route][NATIVE_CASES]++;
    timings[route][NATIVE_TIME] += measuring ? sceKernelGetProcessTimeWide() - started : 0;
}

static void on_after_search(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (pending == PATH_COUNT) {
        return;
    }
    uint32_t count, stack;
    if (uc_reg_read(uc, UC_X86_REG_EAX, &count) != UC_ERR_OK || count != neighbors.count) {
        return;
    }
    if (!count) {
        search_matches = true;
        return;
    }
    uint32_t outputs[3], closest;
    float delta[3], distance;
    search_matches = uc_reg_read(uc, UC_X86_REG_ESP, &stack) == UC_ERR_OK
        && read_guest(uc, stack + 5 * sizeof(uint32_t), outputs, sizeof(outputs))
        && read_guest(uc, outputs[0], &distance, sizeof(distance))
        && read_guest(uc, outputs[1], delta, sizeof(delta))
        && read_guest(uc, outputs[2], &closest, sizeof(closest))
        && memcmp(delta, neighbors.delta, sizeof(delta)) == 0
        && memcmp(&distance, &neighbors.squared_distance, sizeof(distance)) == 0 && closest == neighbors.closest;
}

static void on_reference(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (original_started) {
        timings[route][ORIGINAL_CASES]++;
        timings[route][ORIGINAL_TIME] += sceKernelGetProcessTimeWide() - original_started;
        original_started = 0;
    }
    if (pending == PATH_COUNT) {
        return;
    }
    const ProximityPath path = pending;
    pending = PATH_COUNT;
    ProximityCheck *check = &checks[path];
    uint32_t stack = 0, esi = 0, speed_loss = UINT32_MAX;
    uint16_t status = 0, tags = 0;
    float observed = 0;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_ESI, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&stack, &esi, &status, &tags};
    const bool state = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK
        && stack == entry_stack + 4 && esi == pod_address && status == expected_status && tags == 0xffff;
    const bool output = read_guest(uc, pod_address + SPEED_LOSS, &speed_loss, sizeof(speed_loss))
        && read_guest(uc, pod_address + STEERING, &observed, sizeof(observed))
        && speed_loss == 0 && memcmp(&observed, &steering, sizeof(steering)) == 0;
    if (!search_matches || !state || !output) {
        check->failed = true;
        fprintf(report, "pod_proximity_verify=FAIL path=%u cases=%u search=%d state=%d output=%d"
            " turn=%.9g/%.9g x87=%04x/%04x tags=%04x\n",
            path, check->cases, search_matches, state, output, observed, steering, status, expected_status, tags);
    } else {
        ++check->cases;
        check->changed += changes_steering;
        if (check->cases < VERIFY_CALLS || (path != EMPTY && check->changed < 8)) {
            return;
        }
        check->active = true;
        fprintf(report, "pod_proximity_verify=PASS path=%u cases=%u changed=%u\n", path, check->cases, check->changed);
    }
    fflush(report);
}

bool pod_proximity_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    const uint8_t displaced[] = {0x83, 0xec, 0x60, 0x53, 0x56};
    uint8_t original[sizeof(displaced)], jump[] = {0xe9, 0, 0, 0, 0};
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 11, 0x9d,
        0, 0, 0, 0, 0, 0xe9, 0, 0, 0, 0, 0x9d, 0xc3};
    const uint32_t mode = MODE, start = GATE - (PROXIMITY + (uint32_t)sizeof(jump));
    const uint32_t original_path = PROXIMITY + (uint32_t)sizeof(displaced) - (GATE + 21);
    memcpy(gate + 3, &mode, sizeof(mode));
    memcpy(gate + 11, displaced, sizeof(displaced));
    memcpy(gate + 17, &original_path, sizeof(original_path));
    memcpy(jump + 1, &start, sizeof(start));
    uc_hook hook;
    return uc_mem_read(uc, PROXIMITY, original, sizeof(original)) == UC_ERR_OK
        && memcmp(original, displaced, sizeof(displaced)) == 0
        && uc_mem_map(uc, GATE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, PROXIMITY, jump, sizeof(jump)) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_gate, NULL, GATE, GATE) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_after_search, NULL, AFTER_SEARCH, AFTER_SEARCH) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_reference, NULL, PROXIMITY_CALLER, PROXIMITY_CALLER) == UC_ERR_OK;
}

void pod_proximity_race_start(void)
{
    racing = true;
}

void pod_proximity_present(bool driving)
{
    if (driving) {
        for (unsigned i = 0; i < PATH_COUNT; ++i) {
            fprintf(report, "pod_proximity_frame path=%u arm=%" PRIu64 " probes=%" PRIu64
                " arm_us=%" PRIu64 " x86_us=%" PRIu64 " checked=%u\n", i, timings[i][NATIVE_CASES],
                timings[i][ORIGINAL_CASES], timings[i][NATIVE_TIME], timings[i][ORIGINAL_TIME], checks[i].cases);
        }
        fprintf(report, "pod_proximity_fallback=%u\n", fallback);
    }
    measuring = driving;
    memset(timings, 0, sizeof(timings));
    fallback = 0;
}
