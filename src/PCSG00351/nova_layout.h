#ifndef NOVA_LAYOUT_H
#define NOVA_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

// Nova's live layout tree: every screen is built from layout parts, each with named casts whose
// rectangles the game keeps on its 960 x 544 canvas. Mouse hit areas come from these rectangles,
// so they follow the game's own layout at any window size, aspect and fit mode.

typedef struct NovaRect {
    float left, top, right, bottom;
} NovaRect;

// The part with this key in the group with this id (0x8191abc0), or 0.
uint32_t nova_layout_part(uint32_t group, uint32_t key);
// The parts of the group with this id, in the group's order; returns how many were stored.
unsigned nova_layout_parts(uint32_t group, uint32_t *parts, unsigned limit);
// Every shown part of every group; returns how many were stored.
unsigned nova_layout_shown_parts(uint32_t *parts, unsigned limit);
// A shown part: its own flag +0x430.
bool nova_layout_part_shown(uint32_t part);
// The rectangle of the shown cast with this name in a shown part.
bool nova_layout_cast(uint32_t part, const char *name, NovaRect *rect);
// Where the cast with this name sits in a shown part, shown or not (a hidden arrow keeps its place).
bool nova_layout_cast_placed(uint32_t part, const char *name, NovaRect *rect);
// The part lists the cast, whether or not it has a place: an anchor (Cast_Null..., a cursor's effect node)
// has none.
bool nova_layout_has_cast(uint32_t part, const char *name);
// The part's hit area: its Cast_touch, the zone the game itself registers for touch, when the part
// has one; otherwise the union of its shown casts that have an area (null casts have none). A cast
// that covers the whole canvas is a backdrop, not part of a control, and is left out.
bool nova_layout_area(uint32_t part, NovaRect *rect);
// The picture a shown cast takes from its sheet (+0x3c), or -1. The attack palettes' button casts show
// 2 for square and 1 for triangle (the slot header of AttackPalletCategoryList).
int nova_layout_cast_pattern(uint32_t part, const char *name);
// The union of the shown casts with an area whose names begin with this prefix.
bool nova_layout_casts(uint32_t part, const char *prefix, NovaRect *rect);
bool nova_layout_inside(const NovaRect *rect, float x, float y);
void nova_layout_include(NovaRect *total, const NovaRect *rect, bool *any);
// A scene widget's name, the std::string at +0x74 (vtable +0x4c, 0x815e765c).
bool nova_widget_named(uint32_t widget, const char *name);
// Test aid: every shown part with its casts (nova-layout lines).
void nova_layout_dump(void);

#endif
