#include "menu_order.h"

#include <stddef.h>

enum { MESHES = 2048, SHADOWS = 32 };

typedef struct {
    uint32_t position, generation, next_node;
} Group;

typedef struct {
    uint32_t mesh, next_node;
    uint8_t order, group;  // order: the groups that come before this mesh; group: of a shadow, the first one after it
    bool native;
} Entry;

typedef struct {
    uint32_t start, end, generation;
    unsigned group;
    bool drawn;
} Shadow;

static Group groups[MENU_ORDER_GROUPS + 1];
static Entry entries[MESHES];  // in the order of the walk, the same in which the original comes to those it does not cull
static Shadow shadows[SHADOWS];
static unsigned group_count, placed, entry_count, entry_next, shadow_count;
static bool filled = true, open_shadow, full;  // filled: the last group has a native mesh

void menu_order_begin(void)
{
    group_count = placed = entry_count = entry_next = shadow_count = 0;
    filled = true;
    open_shadow = full = false;
}

void menu_order_original(uint32_t mesh, bool shadow, uint32_t next_node)
{
    if (!mesh) return;
    const unsigned order = filled ? group_count : group_count - 1;
    if (shadow && filled) {
        // Shadows without a native mesh between them share the group behind them.
        if (group_count == MENU_ORDER_GROUPS) full = true;
        else {
            groups[++group_count] = (Group){.next_node = next_node};
            filled = false;
        }
    } else if (shadow) {
        groups[group_count].next_node = next_node;
    }
    if (entry_count == MESHES) {
        full = true;
        return;
    }
    entries[entry_count++] = (Entry){.mesh = mesh, .next_node = next_node, .order = (uint8_t)order,
        .group = shadow ? (uint8_t)group_count : 0};
}

unsigned menu_order_native(uint32_t mesh, uint32_t next_node)
{
    filled = true;
    if (entry_count == MESHES) full = true;
    else entries[entry_count++] = (Entry){.mesh = mesh, .next_node = next_node, .order = (uint8_t)group_count, .native = true};
    return group_count;
}

static void place_until(unsigned group, uint32_t position, uint32_t generation)
{
    while (placed < group && placed < group_count) {
        ++placed;
        groups[placed].position = position;
        groups[placed].generation = generation;
    }
}

static void close_shadow(uint32_t position)
{
    if (open_shadow) shadows[shadow_count - 1].end = position;
    if (open_shadow && shadows[shadow_count - 1].start == position) --shadow_count;  // no face of it in the picture
    open_shadow = false;
}

// The placement of mesh that scene node node draws: of the roots up to this node the last one with the mesh, there the first one. If
// the root has it more than once, *order is that of the last: the original may have culled the others, and a pane must not come before
// the native meshes behind it.
static const Entry *find(uint32_t node, uint32_t mesh, unsigned *order)
{
    unsigned found = entry_count;
    for (unsigned i = entry_next; i < entry_count && entries[i].next_node <= node; ++i) {
        if (entries[i].mesh != mesh) continue;
        if (found == entry_count || entries[i].next_node != entries[found].next_node) found = i;
        if (found == i || !entries[i].group) *order = entries[i].order;
    }
    if (found == entry_count) return NULL;
    entry_next = found + 1;
    return &entries[found];
}

void menu_order_draw(uint32_t node, uint32_t mesh, uint32_t position, uint32_t generation, bool (*skipped)(uint32_t mesh))
{
    if (!group_count) return;
    close_shadow(position);
    unsigned order;
    const Entry *const entry = find(node, mesh, &order);
    if (!entry) {
        // Below a node the walk never saw: the groups of the roots up to this node come first, as all native meshes did until 11.91.
        if (placed == group_count || groups[placed + 1].next_node > node || skipped(mesh)) return;
        while (placed < group_count && groups[placed + 1].next_node <= node) place_until(placed + 1, position, generation);
        return;
    }
    if (entry->native && (order <= placed || skipped(mesh))) return;
    place_until(order, position, generation);
    if (!entry->group) return;
    if (shadow_count == SHADOWS) {
        full = true;
        return;
    }
    shadows[shadow_count++] = (Shadow){.start = position, .end = position, .generation = generation, .group = entry->group};
    open_shadow = true;
}

void menu_order_done(uint32_t position, uint32_t generation)
{
    close_shadow(position);
    place_until(group_count, position, generation);
}

void menu_order_place(unsigned group, uint32_t *position, uint32_t *generation)
{
    *position = groups[group].position;
    *generation = groups[group].generation;
}

unsigned menu_order_drawn(uint32_t index, uint32_t generation, unsigned most, unsigned *late)
{
    // The original joins neighbouring faces of one state, so a draw can hold several shadows. The end of the cache runs up to three
    // corners ahead of the last face (world_renderer_shadow_suspect).
    unsigned drawn = 0;
    *late = 0;
    for (unsigned i = 0; i < shadow_count; ++i) {
        Shadow *const shadow = &shadows[i];
        if (shadow->drawn || shadow->generation != generation || (index < shadow->start && index + 6 < shadow->end)) continue;
        shadow->drawn = true;
        ++drawn;
        *late += most >= shadow->group;
    }
    return drawn;
}

unsigned menu_order_groups(void)
{
    return group_count;
}

bool menu_order_full(void)
{
    return full;
}
