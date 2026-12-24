#include "race_scene_model.h"

#include <stdlib.h>
#include <string.h>

enum {
    MESH_GROUP = 0x3064,
    ORDERED_CHILDREN = 0x5064,
    SELECTOR = 0x5065,
    LOD_SELECTOR = 0x5066,
    TRANSFORM = 0xd064,
    PIVOT_TRANSFORM = 0xd065,
    COMPUTED_TRANSFORM = 0xd066,
    NODE_LIMIT = 4096,
    EDGE_LIMIT = 16384,
    MESH_LIMIT = 4096,
    MESH_HEADER_BYTES = 0x40,
    CONVERTED_POINTER = 0x30,
    CONVERTED_HEADER_BYTES = 0x94,
    CONVERTED_COLORS = 0x54,
    CONVERTED_LIGHT = 0x58,
    CONVERTED_FACES = 0x6c,
    CONVERTED_VERTEX_COUNT = 0x74,
    CONVERTED_FACE_COUNT = 0x7c,
    CONVERTED_SCENE_FIELDS = 0x84,
    CONVERTED_FACE_LIMIT = 65536,
    CONVERTED_VERTEX_LIMIT = 8192,
    LIGHTING_LIMIT_BYTES = 8 * 1024 * 1024,
    NODE_LOOKUP_SIZE = NODE_LIMIT * 2,
    SPAN_PAGE_SIZE = 4096,
    SPAN_BUCKET_SIZE = 64,
    SPAN_PAGE_SLOTS = 1024,
    BRANCH_LIMIT = 512,
    DEPTH_LIMIT = 40,
    VIEW_NODE_HEADER = 0x1c,
    VIEW_NODE_BYTES = 0x58,
    GROUP_MATRICES = 0x34,
};

typedef struct {
    uint32_t type, visible, flags2, light, flags5, count, children;
} GuestNode;

typedef struct {
    uint32_t address;
    GuestNode header;
    uint8_t *live;
    unsigned bytes;
    uint8_t frame[VIEW_NODE_BYTES];
    bool complete;
} SceneNode;

typedef struct {
    uint32_t number, flags, geometry_mode, lighting_mode;
    uint32_t vertices, position_indices, uv_indices, material, material_cell;
    float uv_offset[2], extra_light[4], normal[3];
} SceneFace;

_Static_assert(sizeof(SceneFace) == 0x48 && offsetof(SceneFace, material) == 0x1c, "GOG converted face");

typedef enum { SPAN_NODE, SPAN_EDGES, SPAN_MESH, SPAN_CONVERTED, SPAN_CONVERTED_FACES, SPAN_LIGHTING } SpanKind;
typedef enum {
    REJECT_NONE, REJECT_NODE_ADDRESS, REJECT_NODE_CYCLE, REJECT_NODE_HEADER, REJECT_NODE_TYPE,
    REJECT_NODE_SPAN, REJECT_NODE_CHILDREN, REJECT_MESH_HEADER, REJECT_CONVERTED_HEADER,
    REJECT_ALIAS, REJECT_EDGE_CHANGE, REJECT_NODE_CHANGE, REJECT_CONVERSION_CHANGE, REJECT_CONVERTED_FACES,
    REJECT_CONVERTED_LIGHTING,
} RejectKind;

typedef struct {
    uint32_t address;
    uint8_t *live, *frame;
    unsigned bytes;
    SpanKind kind;
    SceneNode *node;
} SceneSpan;

typedef struct {
    uint32_t address, converted;
    uint8_t mesh[MESH_HEADER_BYTES], visual[CONVERTED_HEADER_BYTES];
} SceneMesh;

typedef struct {
    uint32_t address;
    uint16_t begin[SPAN_PAGE_SIZE / SPAN_BUCKET_SIZE], end[SPAN_PAGE_SIZE / SPAN_BUCKET_SIZE];
    bool used;
} SceneSpanPage;

typedef struct {
    SceneNode nodes[NODE_LIMIT];
    uint32_t edges[EDGE_LIMIT], joined_edges[EDGE_LIMIT];
    SceneMesh meshes[MESH_LIMIT];
    SceneSpan spans[NODE_LIMIT * 2 + MESH_LIMIT * 5];
    SceneFace *faces;
    unsigned face_capacity, face_count;
    uint8_t *lighting;
    unsigned lighting_capacity, lighting_bytes, lighting_refreshes;
    SceneSpanPage span_pages[SPAN_PAGE_SLOTS];
    uint16_t node_lookup[NODE_LOOKUP_SIZE], mesh_lookup[MESH_LIMIT * 2];
    unsigned mesh_count, converted_count, raw_count;
    unsigned node_count, edge_count, span_count;
    unsigned generation, builds, groups;
    uint32_t root, rejected_address, rejected_detail;
    RejectKind rejected_kind;
    unsigned input_bytes, compared_bytes, published_bytes;
    const SceneSpan *recent;
    bool complete, active, indexed, refresh_render_outputs;
} SceneModel;

static SceneModel *model;

_Static_assert(sizeof(GuestNode) == VIEW_NODE_HEADER, "GOG scene node header");

static unsigned node_bytes(uint32_t type)
{
    switch (type) {
        case MESH_GROUP: return 0x3c;
        case ORDERED_CHILDREN: return VIEW_NODE_HEADER;
        case SELECTOR: return 0x20;
        case LOD_SELECTOR: return 0x3c;
        case TRANSFORM: return 0x4c;
        case PIVOT_TRANSFORM: return VIEW_NODE_BYTES;
        case COMPUTED_TRANSFORM: return 0x2c;
        default: return 0;
    }
}

static bool reject(SceneModel *tree, uint32_t address, RejectKind kind, uint32_t detail)
{
    tree->rejected_address = address;
    tree->rejected_kind = kind;
    tree->rejected_detail = detail;
    return false;
}

static uint32_t word(const void *p)
{
    uint32_t result;
    memcpy(&result, p, sizeof(result));
    return result;
}

static bool collect_mesh(SceneModel *tree, RaceSceneResolve *resolve, uint32_t address)
{
    if (!address) return true;
    if (address & 3) return reject(tree, address, REJECT_MESH_HEADER, 0);
    unsigned slot = ((address >> 2) ^ (address >> 12)) % (MESH_LIMIT * 2);
    while (tree->mesh_lookup[slot]) {
        if (tree->meshes[tree->mesh_lookup[slot] - 1].address == address) return true;
        slot = (slot + 1) % (MESH_LIMIT * 2);
    }
    uint8_t *live = resolve(address, MESH_HEADER_BYTES);
    if (!live || tree->mesh_count == MESH_LIMIT) return reject(tree, address, REJECT_MESH_HEADER, tree->mesh_count);
    SceneMesh *mesh = &tree->meshes[tree->mesh_count++];
    tree->mesh_lookup[slot] = tree->mesh_count;
    mesh->address = address;
    mesh->converted = word(live + CONVERTED_POINTER);
    memcpy(mesh->mesh, live, MESH_HEADER_BYTES);
    tree->spans[tree->span_count++] = (SceneSpan){
        .address = address, .live = live, .frame = mesh->mesh, .bytes = MESH_HEADER_BYTES, .kind = SPAN_MESH,
    };

    const void *tag = mesh->converted ? resolve(mesh->converted, 3) : NULL;
    if (!tag || memcmp(tag, "aes", 3)) {
        ++tree->raw_count;
        return true;
    }
    uint8_t *visual = resolve(mesh->converted, CONVERTED_HEADER_BYTES);
    if (!visual) return reject(tree, mesh->converted, REJECT_CONVERTED_HEADER, address);
    memcpy(mesh->visual, visual, CONVERTED_HEADER_BYTES);
    tree->spans[tree->span_count++] = (SceneSpan){
        .address = mesh->converted, .live = visual, .frame = mesh->visual,
        .bytes = CONVERTED_HEADER_BYTES, .kind = SPAN_CONVERTED,
    };
    ++tree->converted_count;
    const unsigned vertices = word(visual + CONVERTED_VERTEX_COUNT);
    if (vertices > CONVERTED_VERTEX_LIMIT) return reject(tree, mesh->converted, REJECT_CONVERTED_LIGHTING, vertices);
    const unsigned lighting_bytes = vertices * 4 * sizeof(float);
    const unsigned lighting_fields[] = {CONVERTED_COLORS, CONVERTED_LIGHT};
    for (unsigned i = 0; lighting_bytes && i < sizeof(lighting_fields) / sizeof(*lighting_fields); ++i) {
        const uint32_t lighting = word(visual + lighting_fields[i]);
        if (!lighting) continue;
        if ((lighting & 3) || lighting > UINT32_MAX - lighting_bytes)
            return reject(tree, lighting, REJECT_CONVERTED_LIGHTING, vertices);
        uint8_t *live_lighting = resolve(lighting, lighting_bytes);
        if (!live_lighting) return reject(tree, lighting, REJECT_CONVERTED_LIGHTING, vertices);
        tree->spans[tree->span_count++] = (SceneSpan){
            .address = lighting, .live = live_lighting, .bytes = lighting_bytes, .kind = SPAN_LIGHTING,
        };
    }
    const uint32_t faces = word(visual + CONVERTED_FACES);
    const unsigned count = word(visual + CONVERTED_FACE_COUNT);
    if (!count) return true;
    if (!faces || faces & 3 || count > CONVERTED_FACE_LIMIT
        || faces > UINT32_MAX - count * sizeof(SceneFace))
        return reject(tree, mesh->converted, REJECT_CONVERTED_FACES, count);
    const size_t bytes = count * sizeof(SceneFace);
    uint8_t *live_faces = resolve(faces, bytes);
    if (!live_faces) return reject(tree, faces, REJECT_CONVERTED_FACES, count);
    tree->spans[tree->span_count++] = (SceneSpan){
        .address = faces, .live = live_faces, .bytes = bytes, .kind = SPAN_CONVERTED_FACES,
    };
    return true;
}

static bool collect(SceneModel *tree, RaceSceneResolve *resolve, uint32_t address, unsigned depth)
{
    if (!address) return true;
    if (depth == DEPTH_LIMIT || (address & 3)) return reject(tree, address, REJECT_NODE_ADDRESS, depth);
    unsigned slot = ((address >> 2) ^ (address >> 12)) % NODE_LOOKUP_SIZE;
    while (tree->node_lookup[slot]) {
        const SceneNode *known = &tree->nodes[tree->node_lookup[slot] - 1];
        if (known->address == address) return known->complete || reject(tree, address, REJECT_NODE_CYCLE, depth);
        slot = (slot + 1) % NODE_LOOKUP_SIZE;
    }

    const GuestNode *header = resolve(address, sizeof(*header));
    if (!header || tree->node_count == NODE_LIMIT) return reject(tree, address, REJECT_NODE_HEADER, tree->node_count);
    const unsigned size = node_bytes(header->type);
    if (!size) return reject(tree, address, REJECT_NODE_TYPE, header->type);
    uint8_t *live = resolve(address, size);
    if (!live || header->count > BRANCH_LIMIT) return reject(tree, address, REJECT_NODE_SPAN, header->count);

    SceneNode *node = &tree->nodes[tree->node_count++];
    tree->node_lookup[slot] = tree->node_count;
    *node = (SceneNode){.address = address, .header = *header, .live = live, .bytes = size};
    memcpy(node->frame, live, size);
    tree->spans[tree->span_count++] = (SceneSpan){address, live, node->frame, size, SPAN_NODE, node};

    const bool group = header->type == MESH_GROUP;
    tree->groups += group;
    if (header->count) {
        const unsigned bytes = header->count * sizeof(uint32_t);
        uint8_t *children = resolve(header->children, bytes);
        if (!children || header->count > EDGE_LIMIT - tree->edge_count)
            return reject(tree, header->children, REJECT_NODE_CHILDREN, header->count);
        uint32_t *edges = tree->edges + tree->edge_count;
        tree->edge_count += header->count;
        memcpy(edges, children, bytes);
        tree->spans[tree->span_count++] = (SceneSpan){
            .address = header->children, .live = children, .frame = (uint8_t *)edges, .bytes = bytes, .kind = SPAN_EDGES,
        };
        for (unsigned i = 0; i < header->count; ++i) {
            const bool valid = group ? collect_mesh(tree, resolve, edges[i])
                : collect(tree, resolve, edges[i], depth + 1);
            if (!valid) return false;
        }
    }

    node->complete = true;
    return true;
}

static int order_spans(const void *left, const void *right)
{
    const SceneSpan *a = left, *b = right;
    return (a->address > b->address) - (a->address < b->address);
}

static SceneSpanPage *span_page(SceneModel *tree, uint32_t address)
{
    const uint32_t page = address & ~(uint32_t)(SPAN_PAGE_SIZE - 1);
    const unsigned page_number = page / SPAN_PAGE_SIZE;
    unsigned slot = (page_number ^ (page_number >> 8)) % SPAN_PAGE_SLOTS;
    for (unsigned attempt = 0; attempt < SPAN_PAGE_SLOTS; ++attempt, slot = (slot + 1) % SPAN_PAGE_SLOTS) {
        SceneSpanPage *entry = &tree->span_pages[slot];
        if (!entry->used || entry->address == page) return entry;
    }
    return NULL;
}

static bool index_spans(SceneModel *tree)
{
    memset(tree->span_pages, 0, sizeof(tree->span_pages));
    for (unsigned i = 0; i < tree->span_count; ++i) {
        const SceneSpan *span = &tree->spans[i];
        const uint32_t last = (span->address + span->bytes - 1) / SPAN_BUCKET_SIZE;
        for (unsigned bucket = span->address / SPAN_BUCKET_SIZE; bucket <= last; ++bucket) {
            const uint32_t address = bucket * SPAN_BUCKET_SIZE;
            SceneSpanPage *page = span_page(tree, address);
            if (!page) return false;
            if (!page->used) {
                page->used = true;
                page->address = address & ~(uint32_t)(SPAN_PAGE_SIZE - 1);
            }
            const unsigned local = (address - page->address) / SPAN_BUCKET_SIZE;
            if (!page->end[local]) page->begin[local] = i;
            page->end[local] = i + 1;
        }
    }
    return true;
}

static bool build(SceneModel *tree, uint32_t root, unsigned generation, RaceSceneResolve *resolve)
{
    tree->generation = generation;
    tree->root = root;
    tree->node_count = tree->edge_count = tree->span_count = tree->groups = 0;
    tree->mesh_count = tree->converted_count = tree->raw_count = tree->face_count = 0;
    tree->rejected_address = tree->rejected_detail = 0;
    tree->rejected_kind = REJECT_NONE;
    tree->recent = NULL;
    memset(tree->node_lookup, 0, sizeof(tree->node_lookup));
    memset(tree->mesh_lookup, 0, sizeof(tree->mesh_lookup));
    ++tree->builds;
    if (!collect(tree, resolve, root, 0)) return false;
    qsort(tree->spans, tree->span_count, sizeof(*tree->spans), order_spans);
    unsigned out = 0;
    for (unsigned i = 0; i < tree->span_count; ++i) {
        const SceneSpan span = tree->spans[i];
        if (out) {
            SceneSpan *previous = &tree->spans[out - 1];
            const unsigned displacement = span.address - previous->address;
            if (displacement < previous->bytes) {
                if (span.kind == SPAN_EDGES && previous->kind == SPAN_EDGES) {
                    const unsigned union_size = displacement + span.bytes;
                    if (union_size > previous->bytes) previous->bytes = union_size;
                    continue;
                }
                if (!displacement && span.bytes == previous->bytes && span.kind == previous->kind
                    && (span.kind == SPAN_CONVERTED || span.kind == SPAN_CONVERTED_FACES || span.kind == SPAN_LIGHTING))
                    continue;
                return reject(tree, span.address, REJECT_ALIAS,
                (previous->kind << 28) | ((span.kind & 3) << 26)
                    | ((previous->bytes & 1023) << 16) | (displacement & 0xffff));
            }
        }
        tree->spans[out++] = span;
    }
    unsigned joined = 0;
    for (unsigned i = 0; i < out; ++i) {
        SceneSpan *span = &tree->spans[i];
        if (span->kind != SPAN_EDGES) continue;
        const unsigned words = span->bytes / sizeof(uint32_t);
        const uint8_t *live = resolve(span->address, span->bytes);
        if (!live || words > EDGE_LIMIT - joined)
            return reject(tree, span->address, REJECT_NODE_CHILDREN, words);
        span->live = (uint8_t *)live;
        span->frame = (uint8_t *)(tree->joined_edges + joined);
        memcpy(span->frame, live, span->bytes);
        joined += words;
    }
    unsigned face_count = 0, lighting_bytes = 0;
    for (unsigned i = 0; i < out; ++i) {
        const SceneSpan *span = &tree->spans[i];
        if (span->kind == SPAN_CONVERTED_FACES) {
            const unsigned count = span->bytes / sizeof(SceneFace);
            if (count > CONVERTED_FACE_LIMIT - face_count)
                return reject(tree, span->address, REJECT_CONVERTED_FACES, face_count + count);
            face_count += count;
        } else if (span->kind == SPAN_LIGHTING) {
            if (span->bytes > LIGHTING_LIMIT_BYTES - lighting_bytes)
                return reject(tree, span->address, REJECT_CONVERTED_LIGHTING, lighting_bytes);
            lighting_bytes += span->bytes;
        }
    }
    if (face_count > tree->face_capacity) {
        SceneFace *faces = realloc(tree->faces, face_count * sizeof(*faces));
        if (!faces) return reject(tree, root, REJECT_CONVERTED_FACES, face_count);
        tree->faces = faces;
        tree->face_capacity = face_count;
    }
    if (lighting_bytes > tree->lighting_capacity) {
        uint8_t *lighting = realloc(tree->lighting, lighting_bytes);
        if (!lighting) return reject(tree, root, REJECT_CONVERTED_LIGHTING, lighting_bytes);
        tree->lighting = lighting;
        tree->lighting_capacity = lighting_bytes;
    }
    tree->lighting_bytes = 0;
    for (unsigned i = 0; i < out; ++i) {
        SceneSpan *span = &tree->spans[i];
        if (span->kind == SPAN_CONVERTED_FACES) {
            span->frame = (uint8_t *)(tree->faces + tree->face_count);
            memcpy(span->frame, span->live, span->bytes);
            tree->face_count += span->bytes / sizeof(SceneFace);
        } else if (span->kind == SPAN_LIGHTING) {
            span->frame = tree->lighting + tree->lighting_bytes;
            memcpy(span->frame, span->live, span->bytes);
            tree->lighting_bytes += span->bytes;
        }
    }
    tree->refresh_render_outputs = false;
    tree->span_count = out;
    tree->indexed = index_spans(tree);
    return tree->span_count != 0;
}

static void refresh_input(SceneModel *tree, const SceneSpan *span, unsigned offset, unsigned bytes)
{
    if (!bytes) return;
    const uint8_t *input = span->live + offset;
    uint8_t *frame = span->frame + offset;
    tree->compared_bytes += bytes;
    if (!memcmp(input, frame, bytes)) return;
    memcpy(frame, input, bytes);
    tree->input_bytes += bytes;
}

static bool refresh(SceneModel *tree)
{
    tree->input_bytes = tree->compared_bytes = tree->published_bytes = 0;
    for (unsigned i = 0; i < tree->span_count; ++i) {
        const SceneSpan *span = &tree->spans[i];
        if (span->kind == SPAN_EDGES) {
            tree->compared_bytes += span->bytes;
            if (memcmp(span->live, span->frame, span->bytes)) return reject(tree, span->address, REJECT_EDGE_CHANGE, 0);
            continue;
        }
        if (span->kind == SPAN_CONVERTED_FACES) {
            // Converted face bindings are renderer outputs. A stock frame
            // can change them, just as it can update the lighting arrays.
            if (!tree->refresh_render_outputs) continue;
            for (unsigned offset = offsetof(SceneFace, material); offset < span->bytes; offset += sizeof(SceneFace))
                refresh_input(tree, span, offset, sizeof(uint32_t));
            continue;
        }
        if (span->kind == SPAN_LIGHTING) {
            if (tree->refresh_render_outputs) refresh_input(tree, span, 0, span->bytes);
            continue;
        }
        if (span->kind != SPAN_NODE) {
            if (span->kind == SPAN_CONVERTED
                && (word(span->live + CONVERTED_COLORS) != word(span->frame + CONVERTED_COLORS)
                    || word(span->live + CONVERTED_LIGHT) != word(span->frame + CONVERTED_LIGHT)
                    || word(span->live + CONVERTED_VERTEX_COUNT) != word(span->frame + CONVERTED_VERTEX_COUNT)))
                return reject(tree, span->address, REJECT_CONVERTED_LIGHTING, word(span->live + CONVERTED_VERTEX_COUNT));
            if (span->kind == SPAN_CONVERTED
                && (word(span->live + CONVERTED_FACES) != word(span->frame + CONVERTED_FACES)
                    || word(span->live + CONVERTED_FACE_COUNT) != word(span->frame + CONVERTED_FACE_COUNT)))
                return reject(tree, span->address, REJECT_CONVERTED_FACES, word(span->live + CONVERTED_FACE_COUNT));
            if (span->kind == SPAN_MESH
                && word(span->live + CONVERTED_POINTER) != word(span->frame + CONVERTED_POINTER))
                return reject(tree, span->address + CONVERTED_POINTER, REJECT_CONVERSION_CHANGE,
                    word(span->live + CONVERTED_POINTER));
            refresh_input(tree, span, 0, span->bytes);
            continue;
        }
        const SceneNode *node = span->node;
        const GuestNode *live = (const GuestNode *)span->live;
        if (live->type != node->header.type || live->count != node->header.count
            || live->children != node->header.children) return reject(tree, span->address, REJECT_NODE_CHANGE, live->children);

        // These flags include trigger visibility, mirror state and lights.
        const unsigned flags_size = offsetof(GuestNode, count) - sizeof(live->type);
        refresh_input(tree, span, sizeof(live->type), flags_size);
        // Bounds and LOD tables are normally static. Keeping this small
        // typed payload fresh also preserves externally animated nodes.
        const unsigned payload = span->bytes - VIEW_NODE_HEADER;
        refresh_input(tree, span, VIEW_NODE_HEADER, payload);
    }
    tree->lighting_refreshes += tree->refresh_render_outputs;
    tree->refresh_render_outputs = false;
    return true;
}

bool race_scene_model_capture_lighting(uint32_t address, size_t bytes, bool *captured)
{
    *captured = false;
    if (!model || !model->active || !bytes) return true;
    const uint64_t end = (uint64_t)address + bytes;
    for (unsigned index = 0; index < model->span_count; ++index) {
        const SceneSpan *span = &model->spans[index];
        if (span->address >= end) break;
        if (span->kind != SPAN_LIGHTING || address >= (uint64_t)span->address + span->bytes) continue;
        const uint32_t offset = address - span->address;
        if (offset >= span->bytes || bytes > span->bytes - offset) return false;
        refresh_input(model, span, offset, bytes);
        *captured = true;
        return true;
    }
    return true;
}

void race_scene_model_reference_drawn(void)
{
    // CPU1 owns the original mesh outputs whenever a frame falls back.
    if (model) model->refresh_render_outputs = true;
}

static bool prepare(uint32_t root, unsigned generation, RaceSceneResolve *resolve)
{
    if (!root || !generation) return false;
    if (!model) model = calloc(1, sizeof(*model));
    if (!model || model->active) return false;
    if (model->root != root || model->generation != generation)
        model->complete = build(model, root, generation, resolve);
    return model->complete;
}

bool race_scene_model_preload(uint32_t root, unsigned generation, RaceSceneResolve *resolve)
{
    if (prepare(root, generation, resolve)) return true;
    // The countdown may precede the final bindings for a course. Let the
    // first actual renderer entry retry the same root after setup completes.
    if (model && !model->active) model->generation = 0;
    return false;
}

bool race_scene_model_begin(uint32_t root, unsigned generation, RaceSceneResolve *resolve)
{
    if (!prepare(root, generation, resolve)) return false;
    if (!refresh(model)) {
        // A replaced node array invalidates the plan before any render work
        // starts. Rebuild only for the next image from the newly live tree.
        model->generation = 0;
        return false;
    }
    model->active = true;
    return true;
}

bool race_scene_model_active(void)
{
    return model && model->active;
}

static void bind_scene_span(RaceSceneScalarBinding *binding, const SceneSpan *span, uint32_t address)
{
    if (!binding) return;
    const uint32_t page = address & ~UINT32_C(4095);
    const uint32_t start = span->address > page ? span->address : page;
    const uint32_t end = span->address + span->bytes;
    const uint32_t limit = end < page + 4096 ? end : page + 4096;
    *binding = (RaceSceneScalarBinding){start, limit - start, span->frame + (start - span->address)};
}

void *race_scene_model_at(uint32_t address, size_t size, RaceSceneScalarBinding *binding)
{
    if (!model || !model->active || !size) return NULL;
    const SceneSpan *span = model->recent;
    if (span && address - span->address < span->bytes
        && size <= span->bytes - (address - span->address)) {
        bind_scene_span(binding, span, address);
        return span->frame + (address - span->address);
    }

    const unsigned count = model->span_count;
    if (address < model->spans[0].address || address >= model->spans[count - 1].address + model->spans[count - 1].bytes)
        return NULL;
    if (model->indexed) {
        const SceneSpanPage *page = span_page(model, address);
        if (!page || !page->used) return NULL;
        const unsigned bucket = (address - page->address) / SPAN_BUCKET_SIZE;
        unsigned i = page->begin[bucket];
        const unsigned end = page->end[bucket];
        for (; i < end; ++i) {
            span = &model->spans[i];
            const uint32_t offset = address - span->address;
            if (offset >= span->bytes || size > span->bytes - offset) continue;
            model->recent = span;
            bind_scene_span(binding, span, address);
            return span->frame + offset;
        }
        return NULL;
    }
    unsigned low = 0, high = count;
    while (low + 1 < high) {
        const unsigned middle = low + (high - low) / 2;
        if (model->spans[middle].address <= address) low = middle;
        else high = middle;
    }
    span = &model->spans[low];
    const uint32_t offset = address - span->address;
    if (offset >= span->bytes || size > span->bytes - offset) return NULL;
    model->recent = span;
    bind_scene_span(binding, span, address);
    return span->frame + offset;
}

void race_scene_model_finish(bool publish)
{
    if (!model || !model->active) return;
    if (publish) {
        for (unsigned i = 0; i < model->span_count; ++i) {
            const SceneSpan *span = &model->spans[i];
            unsigned offset, size;
            switch (span->kind) {
                case SPAN_NODE:
                    if (span->node->header.type != MESH_GROUP) continue;
                    offset = GROUP_MATRICES;
                    size = 2 * sizeof(uint32_t);
                    break;
                case SPAN_MESH:
                    offset = CONVERTED_POINTER;
                    size = sizeof(uint32_t);
                    break;
                case SPAN_CONVERTED:
                    offset = CONVERTED_SCENE_FIELDS;
                    size = CONVERTED_HEADER_BYTES - CONVERTED_SCENE_FIELDS;
                    break;
                case SPAN_LIGHTING:
                    offset = 0;
                    size = span->bytes;
                    break;
                case SPAN_CONVERTED_FACES:
                    for (offset = offsetof(SceneFace, material); offset < span->bytes; offset += sizeof(SceneFace)) {
                        if (word(span->live + offset) == word(span->frame + offset)) continue;
                        memcpy(span->live + offset, span->frame + offset, sizeof(uint32_t));
                        model->published_bytes += sizeof(uint32_t);
                    }
                    continue;
                default: continue;
            }
            if (memcmp(span->live + offset, span->frame + offset, size)) {
                memcpy(span->live + offset, span->frame + offset, size);
                model->published_bytes += size;
            }
        }
    }
    model->active = false;
}

RaceSceneModelStats race_scene_model_stats(void)
{
    if (!model) return (RaceSceneModelStats){0};
    return (RaceSceneModelStats){
        .nodes = model->node_count, .edges = model->edge_count, .builds = model->builds,
        .groups = model->groups, .meshes = model->mesh_count, .converted = model->converted_count,
        .raw = model->raw_count, .faces = model->face_count, .rejected_address = model->rejected_address,
        .lighting_bytes = model->lighting_bytes, .lighting_refreshes = model->lighting_refreshes,
        .rejected_kind = model->rejected_kind, .rejected_detail = model->rejected_detail,
        .input_bytes = model->input_bytes, .compared_bytes = model->compared_bytes, .published_bytes = model->published_bytes,
    };
}

void race_scene_model_close(void)
{
    if (model) {
        free(model->lighting);
        free(model->faces);
    }
    free(model);
    model = NULL;
}
