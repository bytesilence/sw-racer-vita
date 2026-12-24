#include "world_cull.h"
#include "stat_clock.h"

#include "worker_samples.h"

#include "projection_math.h"
#if VITA_GOG_RACE_PLAY
#include "race_tick.h"
#endif

#include <inttypes.h>
#include <arm_neon.h>
#include <math.h>
#include <psp2/kernel/processmgr.h>
#include <unicorn/x86.h>

enum {
    SCENE_RETURN = 0x00483b92, CULL = 0x0044c510, CULL_GROUP_RETURN = 0x0044ca5c, CULL_MESH_RETURN = 0x0044cc17,
    FRUSTUM = 0x00e37480, CAMERA = 0x00df7f2c, CLIP_OFFSET = 0x48, CROSSING_MESHES = 256, GATE = 0x1201a000, MODE = 0x1201b000, PAGE = 4096,
    X87_COMPARE = 0x4500, VERIFY_CALLS = 128, TIMING_INTERVAL = 16,
};

typedef WorldCullFrustum Frustum;

typedef struct {
    uint32_t eax;
    uint16_t status;
} CullResult;

typedef struct {
    unsigned verified, outputs[3], samples, native, reference, fallback;
    uint64_t native_us, reference_us;
    bool active, failed;
} CullPath;

static FILE *report;
static ClipImage image;
static CullPath paths[2], *pending, *timed;
static bool cull_installed;
static CullResult expected;
static uint32_t entry_stack;
static uint64_t reference_started;
static uint8_t mode;
static bool racing, measuring;

static struct {
    const char *name;
    float nominal, limit, near;
    unsigned load, scene, candidates[2], rejected[2], mesh_checks, mesh_rejects, crossings, clipped, unchecked, frustum_tiny;
    uint32_t traced_bounds;
    uint32_t crossing[CROSSING_MESHES], active_clip, previous[3], camera_hash;
    bool active, trace;
    unsigned frame;
} view;
static bool trace_next, watch_every, watch_depth;
static unsigned watch_frame;
static unsigned clear_checked;
static bool clear_failed;

void world_cull_watch(bool every_scene, bool depth, unsigned frame)
{
    watch_every = every_scene;
    watch_depth = depth;
    watch_frame = frame;
}

// Diagnostic: log the depth decisions of the next scene near the limit.
void world_cull_trace_next_scene(void)
{
    trace_next = true;
}

static void trace_depth(unsigned site, uint32_t address, double nearest, double furthest, bool rejected)
{
    if (view.trace && furthest > 0.5 * view.limit)
        fprintf(report, "world_cull_trace scene=%u site=%u box=%08" PRIx32 " nearest=%.1f furthest=%.1f rejected=%u\n",
            view.scene, site, address, nearest, furthest, rejected);
}

void world_cull_view_begin(unsigned load, const char *name, float nominal, float factor, float near, uint32_t camera_hash)
{
    if (load != view.load) view.scene = 0;
    view.load = load;
    view.name = name;
    view.nominal = nominal;
    view.limit = nominal * factor;
    view.near = near;
    view.camera_hash = camera_hash;
    view.active = true;
    view.trace = trace_next || watch_depth;
    view.frame = watch_frame;
    trace_next = false;
    ++view.scene;
    view.mesh_checks = view.mesh_rejects = view.crossings = view.clipped = view.unchecked = view.frustum_tiny = 0;
    view.traced_bounds = 1;
    for (unsigned i = 0; i < 2; ++i) view.candidates[i] = view.rejected[i] = 0;
}

bool world_cull_view_active(void)
{
    return view.active;
}

float world_cull_view_limit(void)
{
    return view.active && view.limit < view.nominal ? view.limit : INFINITY;
}

void world_cull_view_end(void)
{
    if (!view.active) return;
    view.active = false;
    if (view.scene <= 150 || view.scene % 256 == 0 || view.trace || watch_every) {
        if (watch_every) fprintf(report, "world_frame frame=%u scene=%u\n", view.frame, view.scene);
        fprintf(report, "world_distance load=%u scene=%u mode=%s nominal=%.3f limit=%.3f near=%.3f"
            " groups=%u groups_far=%u meshes=%u meshes_far=%u mesh_checks=%u mesh_rejects=%u"
            " mesh_crossings=%u mesh_clipped=%u unchecked=%u frustum_tiny=%u camera=%08" PRIx32 "\n", view.load,
            view.scene, view.name, (double)view.nominal, (double)view.limit, (double)view.near,
            view.candidates[0], view.rejected[0], view.candidates[1], view.rejected[1],
            view.mesh_checks, view.mesh_rejects, view.crossings, view.clipped, view.unchecked,
            view.frustum_tiny, view.camera_hash);
    }
}

static bool depth_range(const float box[2][3], const Frustum *frustum, double *nearest, double *furthest)
{
    *nearest = *furthest = frustum->translation[3];
    for (unsigned axis = 0; axis < 3; ++axis) {
        if (box[0][axis] > box[1][axis]) return false;
        const float coefficient = frustum->coefficients[axis][3];
        *nearest += (double)box[coefficient < 0][axis] * coefficient;
        *furthest += (double)box[coefficient >= 0][axis] * coefficient;
    }
    return true;
}

static bool beyond_view(const float box[2][3], const Frustum *frustum, unsigned site, uint32_t address)
{
    if (!view.active) return false;
    ++view.candidates[site];
    double nearest, furthest;
    if (view.limit >= view.nominal || !depth_range(box, frustum, &nearest, &furthest)) return false;
    const bool rejected = nearest > view.limit + 0.25;
    trace_depth(site, address, nearest, furthest, rejected);
    if (!rejected) return false;
    ++view.rejected[site];
    return true;
}

static uint16_t compare(double left, double right)
{
    return left < right ? 0x0100 : left == right ? 0x4000 : 0;
}

static bool valid_floats(const float *values, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        if (!projection_regular_value(values[i])) {
            return false;
        }
    }
    return true;
}

static double corner_plane(const float products[3][2], unsigned corner, float translation)
{
    const float x = products[0][corner >> 2], y = products[1][(corner >> 1) & 1], z = products[2][corner & 1];
    return (((double)y + x) + z) + translation;
}

static int side_plane(double value, float depth, uint16_t *comparison)
{
    const double upper = depth > 0 ? depth : -depth;
    *comparison = compare(value, upper);
    if (value > upper) {
        return 1;
    }
    *comparison = compare(value, -upper);
    return value < -upper ? -1 : 0;
}

// The same decision from single precision sums, when no corner is close to a plane (09.79). One plane at a time, all eight corners
// at once; the bound on the rounding error is generous. Anything closer goes the exact way below. The callers look at AX only.
static bool classify_clear(const float box[2][3], const Frustum *frustum, bool full, unsigned *visibility)
{
    if (!(box[0][0] <= box[1][0]) || !(box[0][1] <= box[1][1]) || !(box[0][2] <= box[1][2])) return false;
    float32x4_t value[4][2];
    float32x4_t error = vdupq_n_f32(0);
    for (unsigned plane = 0; plane < 4; ++plane) {
        float product[3][2], bound = frustum->translation[plane] < 0 ? -frustum->translation[plane] : frustum->translation[plane];
        for (unsigned axis = 0; axis < 3; ++axis) {
            const float coefficient = frustum->coefficients[axis][plane];
            const float low = product[axis][0] = box[0][axis] * coefficient, high = product[axis][1] = box[1][axis] * coefficient;
            const float a = low < 0 ? -low : low, b = high < 0 ? -high : high;
            bound += a > b ? a : b;
        }
        const float32x2_t z = vld1_f32(product[2]);
        const float32x4_t zz = vaddq_f32(vcombine_f32(z, z), vdupq_n_f32(frustum->translation[plane]));
        const float32x2_t y = vld1_f32(product[1]);
        const float32x4_t yy = vcombine_f32(vdup_lane_f32(y, 0), vdup_lane_f32(y, 1));
        value[plane][0] = vaddq_f32(vaddq_f32(yy, vdupq_n_f32(product[0][0])), zz);
        value[plane][1] = vaddq_f32(vaddq_f32(yy, vdupq_n_f32(product[0][1])), zz);
        error = vmaxq_f32(error, vdupq_n_f32(bound * 0x1p-19f));
    }
    const float32x4_t zero = vdupq_n_f32(0);
    // Per plane and corner: above the upper bound, below the lower bound, or too close to one of them.
    uint32x4_t close = vdupq_n_u32(0), above[3][2], below[3][2];
    for (unsigned half = 0; half < 2; ++half) {
        const float32x4_t depth = value[3][half], size = vabsq_f32(depth);
        close = vorrq_u32(close, vcleq_f32(size, error));
        for (unsigned plane = 0; plane < 2; ++plane) {
            const float32x4_t v = value[plane][half];
            above[plane][half] = vcgtq_f32(v, size);
            below[plane][half] = vcltq_f32(v, vnegq_f32(size));
            close = vorrq_u32(close, vcleq_f32(vabsq_f32(vsubq_f32(vabsq_f32(v), size)), error));
        }
        const uint32x4_t behind = vcleq_f32(depth, zero);
        below[2][half] = behind;
        above[2][half] = vbicq_u32(vcgtq_f32(value[2][half], depth), behind);
        close = vorrq_u32(close, vbicq_u32(vcleq_f32(vabsq_f32(vsubq_f32(value[2][half], depth)), error), behind));
    }
    // Two lanes per question, moved to the ARM side together.
    #define ANY(a, b) vorr_u32(vget_low_u32(vorrq_u32(a, b)), vget_high_u32(vorrq_u32(a, b)))
    #define ALL(a, b) vand_u32(vget_low_u32(vandq_u32(a, b)), vget_high_u32(vandq_u32(a, b)))
    uint32_t flags[8];
    uint32x2_t rejected = vdup_n_u32(0), crossed = vdup_n_u32(0);
    for (unsigned plane = 0; plane < 3; ++plane) {
        // Rejected: all eight corners lie on the same side of one plane.
        const uint32x2_t up = ALL(above[plane][0], above[plane][1]), down = ALL(below[plane][0], below[plane][1]);
        rejected = vorr_u32(rejected, vorr_u32(vpmin_u32(up, up), vpmin_u32(down, down)));
        crossed = vorr_u32(crossed, ANY(vorrq_u32(above[plane][0], above[plane][1]), vorrq_u32(below[plane][0], below[plane][1])));
    }
    const uint32x2_t near_plane = vorr_u32(vget_low_u32(close), vget_high_u32(close));
    vst1_u32(flags, vpmax_u32(near_plane, near_plane));
    vst1_u32(flags + 2, rejected);
    vst1_u32(flags + 4, vpmax_u32(crossed, crossed));
    #undef ANY
    #undef ALL
    if (flags[0]) return false;
    *visibility = flags[2] ? 0 : full && !flags[4] ? 2 : 1;
    return true;
}

static CullResult classify(const float box[2][3], const Frustum *frustum, bool full, uint32_t eax, uint16_t status)
{
    uint16_t comparison;
    for (unsigned i = 0; i < 3; ++i) {
        comparison = compare(box[0][i], box[1][i]);
        if (box[0][i] > box[1][i]) {
            return (CullResult){eax & UINT32_C(0xffff0000), (status & ~X87_COMPARE) | comparison};
        }
    }
    float products[4][3][2];
    for (unsigned plane = 0; plane < 4; ++plane) {
        for (unsigned axis = 0; axis < 3; ++axis) {
            products[plane][axis][0] = box[0][axis] * frustum->coefficients[axis][plane];
            products[plane][axis][1] = box[1][axis] * frustum->coefficients[axis][plane];
        }
    }

    int outside[3] = {-2, -2, -2}, last = 0;
    bool inside[3] = {full, full, full};
    for (unsigned corner = 0; corner < 8; ++corner) {
        // The original rounds the shared depth before comparing each axis.
        const float depth = (float)corner_plane(products[3], corner, frustum->translation[3]);
        last = 0;
        for (unsigned plane = 0; plane < 3; ++plane) {
            if (!inside[plane] && outside[plane] == 0) {
                continue;
            }
            if (plane < 2) {
                last = side_plane(corner_plane(products[plane], corner, frustum->translation[plane]), depth, &comparison);
            } else if (depth > 0) {
                const double value = corner_plane(products[plane], corner, frustum->translation[plane]);
                comparison = compare(value, depth);
                last = value > depth;
            } else {
                comparison = compare(depth, 0);
                last = -1;
            }
            if (last == 0 || outside[plane] == -last) {
                outside[plane] = 0;
            } else if (outside[plane] == -2) {
                outside[plane] = last;
            }
            inside[plane] = inside[plane] && last == 0;
        }
    }
    const unsigned visibility = inside[0] && inside[1] && inside[2] ? 2
        : outside[0] == 0 && outside[1] == 0 && outside[2] == 0;
    return (CullResult){((uint32_t)last & UINT32_C(0xffff0000)) | visibility, (status & ~X87_COMPARE) | comparison};
}

// The frustum's coefficients pass through zero as the camera turns. Values below
// 2^-24 are ordinary input for the plane and depth sums: rejecting them sent whole
// frames to the original culling without the Vita view limit (flicker, 08.37).
static bool valid_frustum_row(const float values[4], bool *tiny)
{
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t bits;
        memcpy(&bits, &values[i], sizeof(bits));
        const unsigned exponent = (bits >> 23) & 255;
        if (exponent > 151) return false;
        *tiny |= (bits & UINT32_C(0x7fffffff)) && exponent < 103;
    }
    return true;
}

static bool valid_frustum(const WorldCullFrustum *frustum)
{
    bool tiny = false;
    if (!valid_frustum_row(frustum->coefficients[0], &tiny) || !valid_frustum_row(frustum->coefficients[1], &tiny)
        || !valid_frustum_row(frustum->coefficients[2], &tiny) || !valid_frustum_row(frustum->translation, &tiny))
        return false;
    if (tiny && view.active) ++view.frustum_tiny;
    return true;
}

bool world_cull_snapshot(uc_engine *uc, WorldCullFrustum *frustum)
{
    return clip_read_guest(uc, &image, FRUSTUM, frustum, sizeof(*frustum)) && valid_frustum(frustum);
}

unsigned world_cull_group_visibility(const WorldCullFrustum *frustum, const float box[2][3], bool group)
{
    unsigned visibility;
    if (clear_checked == 4096 && classify_clear(box, frustum, group, &visibility)) return visibility;
    return classify(box, frustum, group, 0, 0).eax & UINT32_C(0xffff);
}

bool world_cull_box_beyond(const WorldCullFrustum *frustum, const float box[2][3], float limit)
{
    double nearest, furthest;
    return depth_range(box, frustum, &nearest, &furthest) && nearest > limit + 0.25;
}

bool world_cull_group_beyond_far(const WorldCullFrustum *frustum, const float box[2][3])
{
    return view.active && view.limit < view.nominal && world_cull_box_beyond(frustum, box, view.limit);
}

bool world_cull_group_crosses_far(const WorldCullFrustum *frustum, const float box[2][3])
{
    double nearest, furthest;
    return !view.active || !depth_range(box, frustum, &nearest, &furthest) || furthest > view.limit;
}

static bool read_cull(uc_engine *uc, uint32_t address, float box[2][3], Frustum *frustum)
{
    const size_t bytes = 2 * sizeof(box[0]);
    return address && address <= UINT32_MAX - bytes && clip_read_guest(uc, &image, address, box, bytes)
        && world_cull_snapshot(uc, frustum) && valid_floats(box[0], 3) && valid_floats(box[1], 3);
}

bool world_cull_mesh_visibility(uc_engine *uc, uint32_t raw_mesh, bool *visible)
{
    float box[2][3];
    Frustum frustum;
    if (!raw_mesh || !read_cull(uc, raw_mesh + 8, box, &frustum)) return false;
    const CullResult classification = classify(box, &frustum, false, 0, 0);
    *visible = (classification.eax & UINT32_C(0xffff)) != 0;
    return true;
}

bool world_cull_mesh_reject(uc_engine *uc, uint32_t raw_mesh, uint32_t converted)
{
    if (!view.active || view.limit >= view.nominal || !raw_mesh) return false;
    float box[2][3];
    Frustum frustum;
    double nearest, furthest;
    if (!read_cull(uc, raw_mesh + 8, box, &frustum) || !depth_range(box, &frustum, &nearest, &furthest)) return false;
    ++view.mesh_checks;
    trace_depth(2, converted, nearest, furthest, nearest > view.limit + 0.25);
    if (nearest > view.limit + 0.25) {
        ++view.mesh_rejects;
        return true;
    }
    if (converted && furthest > view.limit && view.crossings < CROSSING_MESHES) {
        view.crossing[view.crossings++] = converted;
    }
    return false;
}

bool world_cull_mesh_crossing(uint32_t mesh)
{
    for (unsigned i = 0; i < view.crossings; ++i) {
        if (view.crossing[i] == mesh) return true;
    }
    return false;
}

static bool write_clip_parameters(uc_engine *uc, uint32_t address, const void *values, size_t bytes)
{
#if VITA_GOG_RACE_PLAY
    if (race_tick_scene_tail_producer()) {
        void *owned = race_tick_mapped_write(address, bytes);
        if (!owned) return false;
        memcpy(owned, values, bytes);
        return true;
    }
#endif
    return uc_mem_write(uc, address, values, bytes) == UC_ERR_OK;
}

bool world_cull_tracing(void)
{
    return view.trace && view.active;
}

// Diagnostic (traced scenes): every scene node entry; returns only for nodes
// with flag 8 (they switch the game's bounds checks) or a changed switch.
void world_cull_trace_node(uint32_t node, uint32_t type, uint32_t flags, uint32_t bounds, bool entry, unsigned depth)
{
    if (!view.trace || !view.active || (!entry && !(flags & 8) && bounds == view.traced_bounds)) return;
    fprintf(report, "world_node scene=%u %s depth=%u node=%08" PRIx32 " type=%04" PRIx32 " flags=%08" PRIx32 " bounds=%" PRIu32 "\n",
        view.scene, entry ? "enter" : "leave", depth, node, type, flags, bounds);
    view.traced_bounds = bounds;
}

// Diagnostic (traced scenes): decisions of the port's own draw paths.
void world_cull_trace_event(const char *kind, uint32_t a, uint32_t b, uint32_t c)
{
    if (!view.trace || !view.active) return;
    fprintf(report, "world_event scene=%u %s a=%08" PRIx32 " b=%08" PRIx32 " c=%08" PRIx32 "\n", view.scene, kind, a, b, c);
}

void world_cull_trace_floats(const char *kind, uint32_t id, const float *values, unsigned count)
{
    if (!view.trace || !view.active) return;
    fprintf(report, "world_%s scene=%u id=%08" PRIx32, kind, view.scene, id);
    for (unsigned i = 0; i < count; ++i) fprintf(report, "%c%.2f", i ? ',' : ' ', (double)values[i]);
    fputc('\n', report);
}

bool world_cull_mesh_clip_begin(uc_engine *uc, uint32_t mesh)
{
    if (view.trace && view.active && !view.active_clip)
        fprintf(report, "world_cull_draw scene=%u mesh=%08" PRIx32 " crossing=%u\n", view.scene, mesh,
            (unsigned)world_cull_mesh_crossing(mesh));
    if (view.active_clip || !world_cull_mesh_crossing(mesh)) return false;
    uint32_t camera, clip;
    if (!clip_read_guest(uc, &image, CAMERA, &camera, sizeof(camera)) || !camera
        || !clip_read_guest(uc, &image, camera + CLIP_OFFSET, &clip, sizeof(clip)) || !clip
        || !clip_read_guest(uc, &image, clip, view.previous, sizeof(view.previous))) return false;
    uint32_t parameters[3] = {1, view.previous[1]};
    memcpy(&parameters[2], &view.limit, sizeof(view.limit));
    if (!write_clip_parameters(uc, clip, parameters, sizeof(parameters))) return false;
    view.active_clip = clip;
    ++view.clipped;
    return true;
}

void world_cull_mesh_clip_end(uc_engine *uc)
{
    if (!view.active_clip) return;
    if (!write_clip_parameters(uc, view.active_clip, view.previous, sizeof(view.previous))) {
        fputs("world_distance_error=restore_clip\n", report);
    }
    view.active_clip = 0;
}

#if VITA_GOG_RACE_SCENE
static CullPath preview_paths[2];

WorldCullPreviewMode world_cull_preview(uc_engine *uc, const uint32_t args[3], uint32_t eax,
    uint16_t status, WorldCullPreview *trial)
{
    if (args[0] != CULL_GROUP_RETURN && args[0] != CULL_MESH_RETURN) return CULL_PREVIEW_REFERENCE;
    const unsigned site = args[0] == CULL_MESH_RETURN;
    CullPath *path = &preview_paths[site];
    float box[2][3];
    Frustum frustum;
    if (path->failed || !read_cull(uc, args[1], box, &frustum)) return CULL_PREVIEW_REFERENCE;
    const CullResult checked = classify(box, &frustum, args[2] != 0, eax, status);
    *trial = (WorldCullPreview){.eax = checked.eax, .status = checked.status, .site = site};
    if (!path->active) return CULL_PREVIEW_VERIFY;
    ++path->native;
    return CULL_PREVIEW_NATIVE;
}

void world_cull_preview_verify(const WorldCullPreview *trial, uint32_t eax, uint16_t status, bool complete)
{
    CullPath *path = &preview_paths[trial->site];
    if (!complete) {
        ++path->fallback;
        return;
    }
    if (eax != trial->eax || status != trial->status || (eax & 0xffff) > 2) {
        path->failed = true;
        fprintf(report, "menu_cull_verify=FAIL path=%u checked=%u eax=%08" PRIx32 "/%08" PRIx32
            " status=%04x/%04x\n", trial->site, path->verified, eax, trial->eax, status, trial->status);
        return;
    }
    ++path->outputs[eax & 0xffff];
    if (++path->verified >= VERIFY_CALLS && path->outputs[0] >= 8 && path->outputs[1] + path->outputs[2] >= 8) {
        path->active = true;
        fprintf(report, "menu_cull_verify=PASS path=%u checked=%u results=%u/%u/%u\n", trial->site,
            path->verified, path->outputs[0], path->outputs[1], path->outputs[2]);
    }
}

void world_cull_preview_report(FILE *log)
{
    for (unsigned i = 0; i < 2; ++i) {
        const CullPath *path = &preview_paths[i];
        if (path->native || path->verified || path->fallback || path->failed) {
            fprintf(log, "menu_cull_summary path=%u native=%u checked=%u incomplete=%u failed=%u\n",
                i, path->native, path->verified, path->fallback, path->failed);
        }
    }
}

bool world_cull_recompiled(uc_engine *uc, const uint32_t args[3], uint32_t *eax, uint16_t *status)
{
    WORKER_SCOPE(WORKER_IN_CULL);
    if (args[0] != CULL_GROUP_RETURN && args[0] != CULL_MESH_RETURN) {
        return false;
    }
    const unsigned site = args[0] == CULL_MESH_RETURN;
    CullPath *path = &paths[site];
    const bool use_native = path->active && !path->failed;
    if (!view.active && !use_native) return false;
    const uint64_t start = use_native && measuring ? sceKernelGetSystemTimeWide() : 0;
    float box[2][3];
    Frustum frustum;
    if (!read_cull(uc, args[1], box, &frustum)) return false;
    if (beyond_view(box, &frustum, site, args[1])) {
        *eax = 0;
        return true;
    }
    if (!use_native) {
        ++view.unchecked;
        return false;
    }
    unsigned visibility;
    if (classify_clear(box, &frustum, args[2] != 0, &visibility)) {
        // The first 4096 answers are compared with the exact ones.
        if (clear_checked < 4096 && !clear_failed) {
            const CullResult exact = classify(box, &frustum, args[2] != 0, *eax, *status);
            clear_failed = (exact.eax & UINT32_C(0xffff)) != visibility;
            if (clear_failed || ++clear_checked == 4096)
                fprintf(report, "world_cull_clear_verify=%s checked=%u exact=%u clear=%u\n", clear_failed ? "FAIL" : "PASS", clear_checked,
                    (unsigned)(exact.eax & UINT32_C(0xffff)), visibility);
            visibility = exact.eax & UINT32_C(0xffff);
        }
        if (!clear_failed) {
            *eax = visibility;
            ++path->native;
            if (start) path->native_us += sceKernelGetSystemTimeWide() - start;
            return true;
        }
    }
    const CullResult result = classify(box, &frustum, args[2] != 0, *eax, *status);
    *eax = result.eax;
    *status = result.status;
    ++path->native;
    if (start) path->native_us += sceKernelGetSystemTimeWide() - start;
    return true;
}
#endif

static void stop_on_error(uc_engine *uc, const char *reason)
{
    fprintf(report, "world_cull_error=%s\n", reason);
    fflush(report);
    uc_emu_stop(uc);
}

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    const uint64_t start = measuring ? sceKernelGetSystemTimeWide() : 0;
    pending = timed = NULL;
    uint32_t args[3], eax;
    uint16_t control, status, tags;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_EAX, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&entry_stack, &eax, &control, &status, &tags};
    CullPath *path = NULL;
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if (racing && uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK
        && entry_stack <= UINT32_MAX - sizeof(args) && uc_mem_read(uc, entry_stack, args, sizeof(args)) == UC_ERR_OK
        && (args[0] == CULL_GROUP_RETURN || args[0] == CULL_MESH_RETURN)) {
        path = &paths[args[0] == CULL_MESH_RETURN];
    }
    bool native = false;
    if (path && !path->failed && (control & 0x0f00) == 0x0200 && tags == 0xffff
        && (fpscr & 0x00c00000) == 0) {
        float box[2][3];
        Frustum frustum;
        if (read_cull(uc, args[1], box, &frustum)) {
            if (path->active && measuring && ++path->samples % TIMING_INTERVAL == 0) {
                timed = path;
            } else {
                expected = classify(box, &frustum, args[2] != 0, eax, status);
                native = path->active;
                pending = native ? NULL : path;
            }
        }
    }
    if (path && view.active) {
        float box[2][3];
        Frustum frustum;
        if (read_cull(uc, args[1], box, &frustum) && beyond_view(box, &frustum, args[0] == CULL_MESH_RETURN, args[1])) {
            native = true;
            pending = timed = NULL;
            expected = (CullResult){0, status};
        }
    }
    const uint8_t next = native;
    if (next != mode && uc_mem_write(uc, MODE, &next, sizeof(next)) != UC_ERR_OK) {
        stop_on_error(uc, "gate_write");
        return;
    }
    mode = next;
    if (native) {
        if (uc_reg_write(uc, UC_X86_REG_EAX, &expected.eax) != UC_ERR_OK
            || uc_reg_write(uc, UC_X86_REG_FPSW, &expected.status) != UC_ERR_OK) {
            stop_on_error(uc, "state_write");
            return;
        }
        if (measuring) {
            ++path->native;
            path->native_us += sceKernelGetSystemTimeWide() - start;
        }
    } else if (timed) {
        reference_started = sceKernelGetSystemTimeWide();
    } else if (measuring && path) {
        ++path->fallback;
    }
}

static void on_return(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)size;
    (void)unused;
    CullPath *path = &paths[address == CULL_MESH_RETURN];
    if (timed == path) {
        path->reference_us += sceKernelGetSystemTimeWide() - reference_started;
        ++path->reference;
        timed = NULL;
    }
    if (pending != path) {
        return;
    }
    pending = NULL;
    uint32_t stack = 0, eax = 0;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_EAX, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&stack, &eax, &status, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || stack != entry_stack + 4 || eax != expected.eax || status != expected.status || tags != 0xffff) {
        path->failed = true;
        fprintf(report, "world_cull_verify=FAIL path=%u cases=%u eax=%08" PRIx32 "/%08" PRIx32
            " x87=%04x/%04x tags=%04x\n", address == CULL_MESH_RETURN, path->verified,
            eax, expected.eax, status, expected.status, tags);
        fflush(report);
        return;
    }
    ++path->outputs[eax & 0xffff];
    // Both visible and rejected bounds must be observed before a call site is switched.
    if (++path->verified >= VERIFY_CALLS && path->outputs[0] >= 8 && path->outputs[1] + path->outputs[2] >= 8) {
        path->active = true;
        fprintf(report, "world_cull_verify=PASS path=%u cases=%u results=%u/%u/%u\n", address == CULL_MESH_RETURN,
            path->verified, path->outputs[0], path->outputs[1], path->outputs[2]);
        fflush(report);
    }
}

#if VITA_GOG_RACE_PLAY
static void on_scene_return(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)uc;
    (void)address;
    (void)size;
    (void)unused;
    world_cull_view_end();
}
#endif

bool world_cull_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    const uint8_t displaced[] = {0x8b, 0x4c, 0x24, 0x04, 0x83, 0xec, 0x7c};
    uint8_t original[sizeof(displaced)], jump[] = {0xe9, 0, 0, 0, 0, 0x90, 0x90};
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 13, 0x9d,
        0, 0, 0, 0, 0, 0, 0, 0xe9, 0, 0, 0, 0, 0x9d, 0xc3};
    const uint32_t mode_address = MODE, start = GATE - (CULL + 5);
    const uint32_t original_path = CULL + (uint32_t)sizeof(displaced) - (GATE + 23);
    memcpy(gate + 3, &mode_address, sizeof(mode_address));
    memcpy(gate + 11, displaced, sizeof(displaced));
    memcpy(gate + 19, &original_path, sizeof(original_path));
    memcpy(jump + 1, &start, sizeof(start));
    uc_hook hook;
#if VITA_GOG_RACE_PLAY
    if (uc_hook_add(uc, &hook, UC_HOOK_CODE, on_scene_return, NULL, SCENE_RETURN, SCENE_RETURN) != UC_ERR_OK) return false;
#endif
    cull_installed = uc_mem_read(uc, CULL, original, sizeof(original)) == UC_ERR_OK
        && memcmp(original, displaced, sizeof(displaced)) == 0
        && uc_mem_map(uc, GATE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, CULL, jump, sizeof(jump)) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_gate, NULL, GATE, GATE) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_return, NULL, CULL_GROUP_RETURN, CULL_GROUP_RETURN) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_return, NULL, CULL_MESH_RETURN, CULL_MESH_RETURN) == UC_ERR_OK;
    return cull_installed;
}

void world_cull_race_start(void)
{
    racing = true;
}

// 09.39: both call sites switch to native culling only after their checks against the x86 path.
bool world_cull_verification_pending(void)
{
    if (!cull_installed || !racing) return false;
    for (unsigned i = 0; i < 2; ++i) {
        if (!paths[i].active && !paths[i].failed) return true;
    }
    return false;
}

void world_cull_present(bool driving)
{
    if (driving) {
        for (unsigned i = 0; i < 2; ++i) {
            CullPath *path = &paths[i];
            fprintf(report, "world_cull_frame path=%u native=%u reference=%u fallback=%u native_us=%" PRIu64
                " reference_us=%" PRIu64 " verified=%u\n", i, path->native, path->reference, path->fallback,
                path->native_us, path->reference_us, path->verified);
            path->native = path->reference = path->fallback = 0;
            path->native_us = path->reference_us = 0;
        }
    }
    measuring = driving && stat_clock_on;  // 10.76: two timings per visibility test only with the marker timer-stats
}
