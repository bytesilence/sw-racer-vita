#include "collision_live.h"
#if VITA_GOG_RACE_PLAY
#include "race_tick.h"
#endif
#include "collision_geometry.h"

#include <inttypes.h>
#include <string.h>
#include <unicorn/x86.h>

#include "cpu.h"

enum {
    COLLISION_ITERATE = 0x004439f0, CALL_MODEL_RAY = 0x00444ba7, CALL_MESH_RAY = 0x004450cf,
    FACE_INDEXED = 0x00442720, FACE_SEQUENTIAL = 0x00442c30,
    CALLBACK_INDEXED = 0x00e985ac, CALLBACK_SEQUENTIAL = 0x00e98e20,
    ACCEPT_FRONT = 0x004c1774, ACCEPT_BACK = 0x0050c5cc,
    BBOX_MINIMUM = 0x00e98270, BBOX_MAXIMUM = 0x00e98260, RAY = 0x00e98e40,
    CURRENT_MESH = 0x00e98284, HIT_HEADER = 0x00e98250, HIT_POINT = 0x00e98e60, HIT_NORMAL = 0x00e98290,
    GATE = 0x12010000, MODE = 0x12011000, PAGE = 4096,
    X87_COMPARE_FLAGS = 0x4700, MAX_STRIPS = 256, MAX_STREAM = 4096, MAX_VERTICES = 4096,
    VALIDATION_CALLS = 64, VALIDATION_HITS = 8, VALIDATION_MISSES = 8,
};

typedef enum { TRIANGLES, QUADS, STRIPS, PRIMITIVE_KINDS } Primitive;
typedef struct {int16_t xyz[3];} CollisionVertex;

typedef struct {
    int16_t primitive_count, primitive_type;
    uint32_t lengths, indices, vertices, display_list, render_vertices;
    uint16_t vertex_count, render_vertex_count;
} MeshCollisionData;

typedef struct {
    unsigned count, hits;
    bool failed, active;
    bool bounds_failed, bounds_verified;
    unsigned bounds_checks, bounds_hits;
} CollisionValidation;

static FILE *report;
static ClipImage image;
static CollisionState state;
static CollisionHit initial_hit;
static uint8_t *guest_header, *guest_point, *guest_normal, *guest_mesh;
static CollisionVertex vertex_copy[MAX_VERTICES];
static uint16_t index_copy[MAX_STREAM];
static uint32_t lengths[MAX_STRIPS];
static uint16_t expected_status;
static uint8_t gate_mode;
static unsigned native_calls, fallback_calls, native_faces, native_hits, total_faces;
static unsigned bounds_meshes, bounds_faces, filtered_faces;
static CollisionValidation checks[2][PRIMITIVE_KINDS];
#if VITA_GOG_RACE_PLAY
static CollisionValidation tick_checks[2][PRIMITIVE_KINDS];
#endif
static CollisionValidation *pending;
static bool race, hit_changed;

void L_00442720(CPU *cpu, CollisionState *collision);
void L_00442C30(CPU *cpu, CollisionState *collision);

static void read_hit(CollisionHit *hit)
{
    memcpy(hit, guest_header, sizeof(uint32_t) * 2 + sizeof(float));
    memcpy(hit->point, guest_point, sizeof(hit->point));
    memcpy(hit->normal, guest_normal, sizeof(hit->normal));
}

static bool bounded(const float *values, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        uint32_t bits;
        memcpy(&bits, &values[i], sizeof(bits));
        const unsigned exponent = (bits >> 23) & 255;
        if ((bits & UINT32_C(0x7fffffff)) != 0 && (exponent < 87 || exponent > 167)) {
            return false;
        }
    }
    return true;
}

static const void *read_array(uc_engine *uc, uint32_t address, size_t bytes, void *buffer, bool mapped_reads)
{
    if (!address || (uint64_t)address + bytes > UINT64_C(0x100000000)) {
        return NULL;
    }
    const void *mapped;
#if VITA_GOG_RACE_PLAY
    if (mapped_reads) {
        mapped = race_tick_mapped_read(address, bytes);
    } else
#else
    (void)mapped_reads;
#endif
    mapped = clip_image_pointer(&image, address, bytes);
    if (mapped && (address & 1) == 0) {
        return mapped;
    }
    return clip_read_guest(uc, &image, address, buffer, bytes) ? buffer : NULL;
}

static bool read_query(uc_engine *uc)
{
    return clip_read_guest(uc, &image, ACCEPT_FRONT, &state.accept_front, sizeof(state.accept_front))
        && clip_read_guest(uc, &image, ACCEPT_BACK, &state.accept_back, sizeof(state.accept_back))
        && clip_read_guest(uc, &image, BBOX_MINIMUM, state.minimum, sizeof(state.minimum))
        && clip_read_guest(uc, &image, BBOX_MAXIMUM, state.maximum, sizeof(state.maximum))
        && clip_read_guest(uc, &image, RAY, state.ray, sizeof(state.ray))
        && bounded(state.minimum, 3) && bounded(state.maximum, 3) && bounded(state.ray, 7)
        && bounded(&state.hit.distance, 1);
}

static void run_face(CPU *cpu, uint32_t *args, const CollisionVertex *vertices,
    const uint16_t *indices, unsigned offset, unsigned primitive)
{
    cpu->esp = (uintptr_t)&args[0];
    args[0] = 0;
    args[1] = (uintptr_t)(indices ? vertices : vertices + offset);
    args[2] = primitive;
    if (indices) {
        args[3] = (uintptr_t)(indices + offset);
        L_00442720(cpu, &state);
    } else {
        L_00442C30(cpu, &state);
    }
}

static bool read_stream(uc_engine *uc, const MeshCollisionData *mesh, Primitive primitive, unsigned *stream_size)
{
    if (primitive != STRIPS) {
        *stream_size = mesh->primitive_count * (primitive == QUADS ? 4u : 3u);
        return *stream_size <= MAX_STREAM;
    }
    if (mesh->primitive_count > MAX_STRIPS || mesh->lengths == 0
        || !clip_read_guest(uc, &image, mesh->lengths, lengths, mesh->primitive_count * sizeof(lengths[0]))) {
        return false;
    }
    *stream_size = 0;
    for (unsigned i = 0; i < (unsigned)mesh->primitive_count; ++i) {
        if (lengths[i] < 3 || lengths[i] > MAX_STREAM - *stream_size) {
            return false;
        }
        *stream_size += lengths[i];
    }
    return true;
}

typedef struct {
    int32_t minimum[3], maximum[3];
} IntegerRayBounds;

static IntegerRayBounds integer_ray_bounds(const float minimum[3], const float maximum[3])
{
    IntegerRayBounds bounds;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float low = minimum[axis], high = maximum[axis];
        const int32_t lower = low < INT16_MIN ? INT16_MIN : low > INT16_MAX ? INT16_MAX + 1 : (int32_t)low;
        const int32_t upper = high < INT16_MIN ? INT16_MIN - 1 : high > INT16_MAX ? INT16_MAX : (int32_t)high;
        bounds.minimum[axis] = lower + (low > lower && lower < INT16_MAX + 1);
        bounds.maximum[axis] = upper - (high < upper && upper > INT16_MIN - 1);
    }
    return bounds;
}

static bool outside_ray_bounds(const IntegerRayBounds *bounds, const CollisionVertex *vertices,
    const uint16_t *indices, unsigned offset, unsigned count)
{
    const CollisionVertex *points[4];
    for (unsigned i = 0; i < count; ++i) points[i] = &vertices[indices ? indices[offset+i] : offset+i];
    for (unsigned axis = 0; axis < 3; ++axis) {
        const int32_t lower = bounds->minimum[axis], upper = bounds->maximum[axis];
        unsigned below = 0, above = 0;
        for (unsigned i = 0; i < count; ++i) {
            below += points[i]->xyz[axis] < lower;
            above += points[i]->xyz[axis] > upper;
        }
        if (below == count || above == count) return true;
    }
    return false;
}

static bool run_mesh_faces(const MeshCollisionData *mesh, Primitive primitive, const CollisionVertex *vertices,
    const uint16_t *indices, uint16_t status, bool use_bounds, unsigned *skipped, uint16_t *result_status)
{
    // The translated callbacks use this local x86 stack and private query state.
    uint32_t stack_words[160];
    uint32_t *args = stack_words + 156;
    CPU cpu = {.fpu_sw = status & X87_COMPARE_FLAGS};
    IntegerRayBounds bounds;
    if (use_bounds) bounds = integer_ray_bounds(state.minimum, state.maximum);
    total_faces = *skipped = 0;
    const unsigned count = (unsigned)mesh->primitive_count;
    if (primitive == STRIPS) {
        unsigned offset = 0;
        for (unsigned strip = 0; strip < count; ++strip) {
            const unsigned faces = lengths[strip] - 2;
            for (unsigned i = 0; i < faces; ++i) {
                // The last callback still publishes the original x87 comparison status.
                const bool last = strip + 1 == count && i + 1 == faces;
                if (use_bounds && !last && outside_ray_bounds(&bounds, vertices, indices, offset + i, 3)) {
                    ++*skipped;
                } else {
                    run_face(&cpu, args, vertices, indices, offset + i, i & 1u);
                }
            }
            total_faces += faces;
            offset += lengths[strip];
        }
    } else {
        const bool quad = primitive == QUADS;
        const unsigned points = quad ? 4 : 3;
        for (unsigned i = 0; i < count; ++i) {
            if (use_bounds && i + 1 != count && outside_ray_bounds(&bounds, vertices, indices, i * points, points)) {
                ++*skipped;
            } else {
                run_face(&cpu, args, vertices, indices, i * points, quad ? 2 : 0);
            }
        }
        total_faces = count;
    }
    if (cpu.fpu_top != 0) return false;
    *result_status = (status & ~X87_COMPARE_FLAGS) | (cpu.fpu_sw & X87_COMPARE_FLAGS);
    return true;
}

static CollisionValidation *prepare_data(uc_engine *uc, const uint32_t call[2], uint16_t status,
    CollisionValidation validations[2][PRIMITIVE_KINDS], bool mapped_reads, bool use_native, bool use_bounds)
{
    if (call[0] != CALL_MODEL_RAY + 5 && call[0] != CALL_MESH_RAY + 5) return NULL;
    MeshCollisionData mesh;
    if (call[1] == 0 || call[1] > UINT32_MAX - 0x3c
        || !clip_read_guest(uc, &image, call[1] + 0x20, &mesh, sizeof(mesh))
        || mesh.vertices == 0 || mesh.vertex_count == 0 || mesh.vertex_count > MAX_VERTICES || mesh.primitive_count <= 0) {
        return NULL;
    }
    Primitive primitive;
    switch (mesh.primitive_type) {
        case 3: primitive = TRIANGLES; break;
        case 4: primitive = QUADS; break;
        case 5: case 7: primitive = STRIPS; break;
        default: return NULL;
    }
    CollisionValidation *validation = &validations[mesh.indices != 0][primitive];
    uint32_t callback;
    if (validation->failed || (!use_native && validation->active) || !clip_read_guest(uc, &image,
        mesh.indices ? CALLBACK_INDEXED : CALLBACK_SEQUENTIAL, &callback, sizeof(callback))
        || callback != (mesh.indices ? FACE_INDEXED : FACE_SEQUENTIAL)) {
        return NULL;
    }
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if (fpscr & UINT32_C(0x00c00000)) {
        return NULL;
    }

    unsigned stream_size;
    if (!read_stream(uc, &mesh, primitive, &stream_size)) {
        return NULL;
    }
    const uint16_t *indices = NULL;
    unsigned vertex_count = stream_size;
    if (mesh.indices) {
        indices = read_array(uc, mesh.indices, stream_size * sizeof(*indices), index_copy, mapped_reads);
        if (!indices) {
            return NULL;
        }
        vertex_count = 0;
        for (unsigned i = 0; i < stream_size; ++i) {
            if (indices[i] >= vertex_count) {
                vertex_count = (unsigned)indices[i] + 1;
            }
        }
    }
    if (vertex_count > mesh.vertex_count) {
        return NULL;
    }
    const CollisionVertex *vertices = read_array(uc, mesh.vertices, vertex_count * sizeof(*vertices), vertex_copy, mapped_reads);
    if (!vertices) {
        return NULL;
    }
    read_hit(&initial_hit);
    state.hit = initial_hit;
    state.mesh = call[1];
    if (!read_query(uc)) {
        return NULL;
    }

    unsigned skipped = 0;
    const bool inspect_bounds = use_bounds && validation->active && !validation->bounds_failed;
    if (inspect_bounds && !validation->bounds_verified) {
        uint16_t filtered_status = 0;
        const bool filtered = run_mesh_faces(&mesh, primitive, vertices, indices, status, true, &skipped, &filtered_status);
        const CollisionHit filtered_hit = state.hit;
        state.hit = initial_hit;
        if (!run_mesh_faces(&mesh, primitive, vertices, indices, status, false, &skipped, &expected_status)) return NULL;
        if (!filtered || memcmp(&state.hit, &filtered_hit, sizeof(filtered_hit)) || filtered_status != expected_status) {
            validation->bounds_failed = true;
            fprintf(report, "collision_bounds_verify=FAIL indexed=%u primitive=%u checks=%u status=%04x/%04x\n",
                mesh.indices != 0, primitive, validation->bounds_checks, filtered_status, expected_status);
        } else {
            ++validation->bounds_checks;
            validation->bounds_hits += memcmp(&initial_hit, &state.hit, sizeof(initial_hit)) != 0;
            const unsigned hits = validation->bounds_hits, misses = validation->bounds_checks - hits;
            if (validation->bounds_checks >= 128 && hits >= 4 && misses >= 8) {
                validation->bounds_verified = true;
                fprintf(report, "collision_bounds_verify=PASS indexed=%u primitive=%u checks=%u hits=%u misses=%u\n",
                    mesh.indices != 0, primitive, validation->bounds_checks, hits, misses);
            }
        }
    } else {
        if (!run_mesh_faces(&mesh, primitive, vertices, indices, status, inspect_bounds, &skipped, &expected_status)) {
            return NULL;
        }
        if (inspect_bounds) {
            ++bounds_meshes;
            bounds_faces += total_faces;
            filtered_faces += skipped;
        }
    }
    hit_changed = memcmp(&initial_hit, &state.hit, sizeof(initial_hit)) != 0;
    return validation;
}

static CollisionValidation *prepare(uc_engine *uc)
{
    uint32_t stack, call[2];
    uint16_t control, status, tags;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&stack, &control, &status, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(*regs)) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff
        || uc_mem_read(uc, stack, call, sizeof(call)) != UC_ERR_OK) return NULL;
    return prepare_data(uc, call, status, checks, false, true, false);
}

#if VITA_GOG_RACE_PLAY
static unsigned tick_attempts, tick_original, tick_shadow, tick_native, tick_hits;

CollisionTickCounters collision_tick_counters(void)
{
    return (CollisionTickCounters){tick_attempts, tick_native, tick_original, tick_shadow, tick_hits,
        bounds_meshes, bounds_faces, filtered_faces};
}
static struct {
    CollisionHit before;
    uint32_t mesh, resume, stack, hash;
    unsigned calls, hits, incomplete;
} tick_trace = {.hash = UINT32_C(2166136261)};

void collision_tick_trace_block(uint32_t pc, uint32_t stack, uint16_t status)
{
    if (tick_trace.resume && pc == tick_trace.resume && stack == tick_trace.stack + 4) {
        CollisionHit hit;
        read_hit(&hit);
        uint32_t words[sizeof(hit) / sizeof(uint32_t)];
        memcpy(words, &hit, sizeof(hit));
        tick_trace.hash = (tick_trace.hash ^ tick_trace.mesh) * UINT32_C(16777619);
        tick_trace.hash = (tick_trace.hash ^ status) * UINT32_C(16777619);
        for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
            tick_trace.hash = (tick_trace.hash ^ words[i]) * UINT32_C(16777619);
        }
        ++tick_trace.calls;
        tick_trace.hits += memcmp(&hit, &tick_trace.before, sizeof(hit)) != 0;
        tick_trace.resume = 0;
    }
    if (pc != COLLISION_TICK_ENTRY) return;
    uint32_t args[2];
    const void *mapped = race_tick_mapped_stack(stack, sizeof(args));
    if (!race || !mapped) return;
    memcpy(args, mapped, sizeof(args));
    if (tick_trace.resume) ++tick_trace.incomplete;
    tick_trace.resume = args[0];
    tick_trace.mesh = args[1];
    tick_trace.stack = stack;
    read_hit(&tick_trace.before);
}

void collision_tick_trace_frame(unsigned frame)
{
    fprintf(report, "collision_replay frame=%u calls=%u hits=%u incomplete=%u digest=%08" PRIx32 "\n",
        frame, tick_trace.calls, tick_trace.hits, tick_trace.incomplete + (tick_trace.resume != 0), tick_trace.hash);
    tick_trace.resume = 0;
    tick_trace.hash = UINT32_C(2166136261);
    tick_trace.calls = tick_trace.hits = tick_trace.incomplete = 0;
}

CollisionTickMode collision_tick_prepare(uc_engine *uc, CollisionTickCall *call, uint32_t stack, uint16_t status, bool use_native, bool use_bounds)
{
    ++tick_attempts;
    uint32_t args[2];
    const void *mapped = race_tick_mapped_stack(stack, sizeof(args));
    if (!race || !mapped) {
        ++tick_original;
        return COLLISION_ORIGINAL;
    }
    memcpy(args, mapped, sizeof(args));
    CollisionValidation *validation = prepare_data(uc, args, status, tick_checks, true, use_native, use_bounds);
    if (!validation) {
        ++tick_original;
        return COLLISION_ORIGINAL;
    }
    const bool indexed = validation == &tick_checks[1][TRIANGLES]
        || validation == &tick_checks[1][QUADS] || validation == &tick_checks[1][STRIPS];
    *call = (CollisionTickCall){.stack = stack, .resume = args[0], .mesh = state.mesh, .hit = state.hit,
        .status = expected_status, .primitive = validation - tick_checks[indexed], .faces = total_faces,
        .indexed = indexed, .hit_changed = hit_changed, .pending = !validation->active};
    if (call->pending) {
        ++tick_shadow;
        return COLLISION_SHADOW;
    }
    return COLLISION_APPLY;
}

void collision_tick_verify(const CollisionTickCall *call, uint16_t status, bool returns_zero)
{
    CollisionValidation *validation = &tick_checks[call->indexed][call->primitive];
    uint32_t mesh;
    CollisionHit observed;
    memcpy(&mesh, guest_mesh, sizeof(mesh));
    read_hit(&observed);
    if (mesh != call->mesh || memcmp(&observed, &call->hit, sizeof(observed))
        || ((status ^ call->status) & X87_COMPARE_FLAGS) || !returns_zero) {
        validation->failed = true;
        fprintf(report, "collision_tick_verify=FAIL indexed=%u kind=%u cases=%u\n",
            call->indexed, call->primitive, validation->count);
        return;
    }
    ++validation->count;
    validation->hits += call->hit_changed;
    const unsigned misses = validation->count - validation->hits;
    if (validation->count >= VALIDATION_CALLS && validation->hits >= VALIDATION_HITS && misses >= VALIDATION_MISSES) {
        validation->active = true;
        fprintf(report, "collision_tick_verify=PASS indexed=%u kind=%u cases=%u hits=%u misses=%u\n",
            call->indexed, call->primitive, validation->count, validation->hits, misses);
    }
}

void collision_tick_bounds_summary(FILE *log)
{
    fprintf(log, "collision_tick_summary attempts=%u native=%u original=%u shadow=%u hits=%u\n",
        tick_attempts, tick_native, tick_original, tick_shadow, tick_hits);
    fprintf(log, "collision_bounds_summary meshes=%u faces=%u skipped=%u\n",
        bounds_meshes, bounds_faces, filtered_faces);
}

void collision_tick_apply(const CollisionTickCall *call)
{
    ++tick_native;
    tick_hits += call->hit_changed;
    memcpy(guest_mesh, &call->mesh, sizeof(call->mesh));
    if (call->hit_changed) {
        memcpy(guest_header, &call->hit, sizeof(uint32_t) * 2 + sizeof(float));
        memcpy(guest_point, call->hit.point, sizeof(call->hit.point));
        memcpy(guest_normal, call->hit.normal, sizeof(call->hit.normal));
        ++native_hits;
    }
    ++native_calls;
    native_faces += call->faces;
}
#endif

static void stop_on_error(uc_engine *uc, const char *reason)
{
    fprintf(report, "collision_batch_error=%s\n", reason);
    fflush(report);
    uc_emu_stop(uc);
}

static bool set_gate(uc_engine *uc, uint8_t mode)
{
    if (mode != gate_mode && uc_mem_write(uc, MODE, &mode, sizeof(mode)) != UC_ERR_OK) {
        stop_on_error(uc, "gate_write");
        return false;
    }
    gate_mode = mode;
    return true;
}

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    pending = NULL;
    CollisionValidation *validation = race ? prepare(uc) : NULL;
    if (!validation || !validation->active) {
        ++fallback_calls;
        if (set_gate(uc, 0)) {
            pending = validation;
        }
        return;
    }
    if (!set_gate(uc, 1)) {
        return;
    }
    if (uc_reg_write(uc, UC_X86_REG_FPSW, &expected_status) != UC_ERR_OK) {
        stop_on_error(uc, "status_write");
        return;
    }
    memcpy(guest_mesh, &state.mesh, sizeof(state.mesh));
    if (hit_changed) {
        memcpy(guest_header, &state.hit, sizeof(uint32_t) * 2 + sizeof(float));
        memcpy(guest_point, state.hit.point, sizeof(state.hit.point));
        memcpy(guest_normal, state.hit.normal, sizeof(state.hit.normal));
        ++native_hits;
    }
    ++native_calls;
    native_faces += total_faces;
}

static void on_reference(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!pending) {
        return;
    }
    CollisionValidation *validation = pending;
    pending = NULL;
    uint32_t mesh;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&status, &tags};
    const bool registers = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK
        && status == expected_status && tags == 0xffff;
    memcpy(&mesh, guest_mesh, sizeof(mesh));
    CollisionHit observed;
    read_hit(&observed);
    const bool output = mesh == state.mesh && memcmp(&observed, &state.hit, sizeof(observed)) == 0;
    const bool indexed = validation == &checks[1][TRIANGLES] || validation == &checks[1][QUADS]
        || validation == &checks[1][STRIPS];
    const unsigned primitive = validation - checks[indexed];
    if (!output || !registers) {
        validation->failed = true;
        fprintf(report, "collision_batch_verify=FAIL indexed=%u kind=%u cases=%u hits=%u output=%d"
            " distance=%.9g/%.9g normal=%.9g,%.9g,%.9g/%.9g,%.9g,%.9g x87=%04x/%04x tags=%04x\n",
            indexed, primitive, validation->count, validation->hits, output,
            observed.distance, state.hit.distance, observed.normal[0], observed.normal[1], observed.normal[2],
            state.hit.normal[0], state.hit.normal[1], state.hit.normal[2], status, expected_status, tags);
        fflush(report);
        return;
    }
    ++validation->count;
    validation->hits += hit_changed;
    const unsigned misses = validation->count - validation->hits;
    if (validation->count >= VALIDATION_CALLS && validation->hits >= VALIDATION_HITS && misses >= VALIDATION_MISSES) {
        validation->active = true;
        fprintf(report, "collision_batch_verify=PASS indexed=%u kind=%u cases=%u hits=%u misses=%u\n",
            indexed, primitive, validation->count, validation->hits, misses);
        fflush(report);
    }
}

static bool patch_call(uc_engine *uc, uint32_t address)
{
    uint8_t original[5], call[] = {0xe8, 0, 0, 0, 0};
    const uint32_t expected = COLLISION_ITERATE - (address + sizeof(call));
    const uint32_t target = GATE - (address + sizeof(call));
    memcpy(call + 1, &target, sizeof(target));
    return uc_mem_read(uc, address, original, sizeof(original)) == UC_ERR_OK
        && original[0] == 0xe8 && memcmp(original + 1, &expected, sizeof(expected)) == 0
        && uc_mem_write(uc, address, call, sizeof(call)) == UC_ERR_OK;
}

bool collision_live_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    guest_header = clip_image_pointer(&image, HIT_HEADER, 12);
    guest_point = clip_image_pointer(&image, HIT_POINT, 12);
    guest_normal = clip_image_pointer(&image, HIT_NORMAL, 12);
    guest_mesh = clip_image_pointer(&image, CURRENT_MESH, 4);
    // Both ray callers discard the 0.0 x87 result. Preserve that return and the callee-saved registers.
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 6, 0x9d, 0xe9, 0, 0, 0, 0,
        0x9d, 0xd9, 0xee, 0xc3};
    const uint32_t mode = MODE, normal = COLLISION_ITERATE - (GATE + 16);
    memcpy(gate + 3, &mode, sizeof(mode));
    memcpy(gate + 12, &normal, sizeof(normal));
    uc_hook hook;
    if (!guest_header || !guest_point || !guest_normal || !guest_mesh
        || uc_mem_map(uc, GATE, PAGE, UC_PROT_READ | UC_PROT_EXEC) != UC_ERR_OK
        || uc_mem_map(uc, MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) != UC_ERR_OK
        || uc_mem_write(uc, GATE, gate, sizeof(gate)) != UC_ERR_OK
        || !patch_call(uc, CALL_MODEL_RAY) || !patch_call(uc, CALL_MESH_RAY)
        || uc_hook_add(uc, &hook, UC_HOOK_CODE, on_gate, NULL, GATE, GATE) != UC_ERR_OK) {
        return false;
    }
    const uint32_t returns[] = {0x00443ab8, 0x00443aed, 0x00443b21, 0x00443bbe, 0x00443bea, 0x00443c15};
    for (unsigned i = 0; i < sizeof(returns) / sizeof(returns[0]); ++i) {
        if (uc_hook_add(uc, &hook, UC_HOOK_CODE, on_reference, NULL, returns[i], returns[i]) != UC_ERR_OK) {
            return false;
        }
    }
    return true;
}

void collision_live_race_start(void)
{
    race = true;
}

void collision_live_present(bool driving)
{
    if (driving) {
        fprintf(report, "collision_batch_frame arm=%u fallback=%u faces=%u hits=%u\n",
            native_calls, fallback_calls, native_faces, native_hits);
    }
    native_calls = fallback_calls = native_faces = native_hits = 0;
}
