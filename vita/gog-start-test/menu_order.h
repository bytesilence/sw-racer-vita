#ifndef MENU_ORDER_H
#define MENU_ORDER_H

#include <stdbool.h>
#include <stdint.h>

// 11.92 (point 83): the place of the native meshes of a menu scene between the meshes the original draws. Its face cache is drawn in
// the order of insertion, and a ground shadow (face flag 0x400) lies on the near plane: what comes before it is under the shadow (the
// floor), what comes after it covers the shadow (the pod). Every shadow therefore begins a new group of native meshes. A group waits
// for the place in the face cache at which the original would have inserted it, as the own pod's groups in the race (player_order).
enum { MENU_ORDER_GROUPS = 16 };

void menu_order_begin(void);
// The walk of a root, in the order of the original: each mesh the original draws and each native one, with its group (0: before every
// shadow). next_node: the scene node the original queues next.
void menu_order_original(uint32_t mesh, bool shadow, uint32_t next_node);
unsigned menu_order_native(uint32_t mesh, uint32_t next_node);
// Before rdModel3_DrawMesh of a scene node, and at the end of the scene. position, generation: the end of the original's face cache.
// skipped: is the mesh drawn natively, so that nothing of it goes into the cache? A native mesh can go back to the original after the
// walk (menu_drop_shared, preview_drop_unlit).
void menu_order_draw(uint32_t node, uint32_t mesh, uint32_t position, uint32_t generation, bool (*skipped)(uint32_t mesh));
void menu_order_done(uint32_t position, uint32_t generation);
void menu_order_place(unsigned group, uint32_t *position, uint32_t *generation);

// The original's draw whose last face is at index, with the native groups up to most already on the picture: the shadows in it, and in
// *late those that lie on a group which should cover them.
unsigned menu_order_drawn(uint32_t index, uint32_t generation, unsigned most, unsigned *late);
unsigned menu_order_groups(void);
bool menu_order_full(void);         // more shadows or meshes than room: some shadows lie on what should cover them

#endif
