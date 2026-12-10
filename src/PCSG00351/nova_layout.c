#include "nova_layout.h"

#include "rt.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

extern uint64_t display_frames(void);

// Layout manager *0x82493fe4: groups at +0x28..+0x2c, a group's id at +0x1c and its parts at
// +0x4..+0x8. A part (vtable 0x8241ad9c) keeps its key at +0x3cc, its shown flag at +0x430, its
// layout data at +0x158 and its casts at +0x2ec, 0x110 bytes apiece. A cast's world matrix is
// +0x94..+0xa8 (a, b, c, d, x, y): its pivot sits at +0xa4/+0xa8 and its scale is +0x94 across and
// +0xa0 down. The pivot's offset into the cast is +0xb8/+0xbc and its size +0x24/+0x28, both in the
// cast's own units; its world visibility is +0xb4. +0x4c..+0x68 are a picture's texture
// coordinates, not a scale (a null or text cast keeps 1.0 there).
enum {
    LAYOUT_MANAGER = 0x82493fe4u,
    PART_VTABLE = 0x8241ad9cu,
    PART_KEY = 0x3ccu,
    PART_SHOWN = 0x430u,
    PART_DATA = 0x158u,
    PART_KIND = 0x24u,
    PART_CASTS = 0x2ecu,
    CAST_SIZE = 0x110u,
    GROUP_LIMIT = 512,
    PART_LIMIT = 512,
    CAST_LIMIT = 512,
};

static float guest_float(uint32_t address)
{
    const uint32_t bits = RD32(address);
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static bool vector(uint32_t begin, uint32_t end, unsigned limit)
{
    return begin && !(begin & 3u) && end >= begin && !((end - begin) & 3u) && (end - begin) / 4u <= limit;
}

uint32_t nova_layout_part(uint32_t group_id, uint32_t key)
{
    const uint32_t manager = RD32(LAYOUT_MANAGER);
    if (!manager || group_id == 0xffffffffu || key == 0xffffffffu)
        return 0;
    const uint32_t groups = RD32(manager + 0x28u), groups_end = RD32(manager + 0x2cu);
    if (!vector(groups, groups_end, GROUP_LIMIT))
        return 0;
    for (uint32_t g = groups; g < groups_end; g += 4u) {
        const uint32_t group = RD32(g);
        if (!group || RD32(group + 0x1cu) != group_id)
            continue;
        const uint32_t parts = RD32(group + 4u), parts_end = RD32(group + 8u);
        if (!vector(parts, parts_end, PART_LIMIT))
            return 0;
        for (uint32_t p = parts; p < parts_end; p += 4u) {
            const uint32_t part = RD32(p);
            if (part && RD32(part) == PART_VTABLE && RD32(part + PART_KEY) == key)
                return part;
        }
        return 0;
    }
    return 0;
}

unsigned nova_layout_parts(uint32_t group_id, uint32_t *out, unsigned limit)
{
    const uint32_t manager = RD32(LAYOUT_MANAGER);
    const uint32_t groups = manager ? RD32(manager + 0x28u) : 0, groups_end = manager ? RD32(manager + 0x2cu) : 0;
    if (group_id == 0xffffffffu || !vector(groups, groups_end, GROUP_LIMIT))
        return 0;
    for (uint32_t g = groups; g < groups_end; g += 4u) {
        const uint32_t group = RD32(g);
        if (!group || RD32(group + 0x1cu) != group_id)
            continue;
        const uint32_t parts = RD32(group + 4u), parts_end = RD32(group + 8u);
        unsigned count = 0;
        if (!vector(parts, parts_end, PART_LIMIT))
            return 0;
        for (uint32_t p = parts; p < parts_end && count < limit; p += 4u) {
            const uint32_t part = RD32(p);
            if (part && RD32(part) == PART_VTABLE)
                out[count++] = part;
        }
        return count;
    }
    return 0;
}

unsigned nova_layout_shown_parts(uint32_t *out, unsigned limit)
{
    const uint32_t manager = RD32(LAYOUT_MANAGER);
    const uint32_t groups = manager ? RD32(manager + 0x28u) : 0, groups_end = manager ? RD32(manager + 0x2cu) : 0;
    unsigned count = 0;
    if (!vector(groups, groups_end, GROUP_LIMIT))
        return 0;
    for (uint32_t g = groups; g < groups_end && count < limit; g += 4u) {
        const uint32_t group = RD32(g);
        const uint32_t parts = group ? RD32(group + 4u) : 0, parts_end = group ? RD32(group + 8u) : 0;
        if (!vector(parts, parts_end, PART_LIMIT))
            continue;
        for (uint32_t p = parts; p < parts_end && count < limit; p += 4u)
            if (nova_layout_part_shown(RD32(p)))
                out[count++] = RD32(p);
    }
    return count;
}

bool nova_layout_part_shown(uint32_t part)
{
    return part && RD32(part) == PART_VTABLE && RD8(part + PART_SHOWN);
}

// The cast table of a part: count, entries and the narrow name table, as the layout data holds them.
static uint32_t cast_section(uint32_t part, uint32_t *count, uint32_t *names)
{
    const uint32_t data = RD32(part + PART_DATA);
    if (!data || RD32(part + PART_KIND) != 1u)
        return 0;
    const uint32_t section = data + RD32(data + 0xcu);
    *count = RD32(section);
    if (*count > CAST_LIMIT)
        return 0;
    *names = RD32(section + 4u) ? section + *count * 4u + 8u : 0;
    if (*names && (RD16(*names + 2u) & 0xffu) == 2u)
        *names = 0;  // wide names: none of the parts the adapter uses
    return section;
}

static const char *cast_name(uint32_t names, uint32_t index)
{
    if (!names || index >= RD16(names))
        return "";
    return (const char *)G(names + RD32(names + 4u + index * 4u));
}

static uint32_t cast_type(uint32_t section, uint32_t index)
{
    return RD32(section + RD32(section + 8u + index * 4u)) & 7u;
}

static bool cast_rect(uint32_t part, uint32_t index, bool need_shown, NovaRect *rect)
{
    const uint32_t cast = RD32(part + PART_CASTS) + index * CAST_SIZE;
    if (need_shown && !RD32(cast + 0xb4u))
        return false;
    float across = guest_float(cast + 0x94u), down = guest_float(cast + 0xa0u);
    if (!(across > 0.001f && down > 0.001f && across < 100.0f && down < 100.0f))
        across = down = 1.0f;  // a hidden cast may keep an empty matrix; its place is unscaled
    const float left = guest_float(cast + 0xa4u) - guest_float(cast + 0xb8u) * across;
    const float top = guest_float(cast + 0xa8u) - guest_float(cast + 0xbcu) * down;
    const float width = guest_float(cast + 0x24u) * across;
    const float height = guest_float(cast + 0x28u) * down;
    // NaN fails every comparison, so only a real area on or near the canvas passes.
    if (!(width >= 1.0f && height >= 1.0f && width <= 2000.0f && height <= 2000.0f &&
          left > -2000.0f && left < 2000.0f && top > -2000.0f && top < 2000.0f))
        return false;
    *rect = (NovaRect){left, top, left + width, top + height};
    return true;
}

void nova_layout_include(NovaRect *total, const NovaRect *rect, bool *any)
{
    if (!*any) {
        *total = *rect;
        *any = true;
        return;
    }
    if (rect->left < total->left)
        total->left = rect->left;
    if (rect->top < total->top)
        total->top = rect->top;
    if (rect->right > total->right)
        total->right = rect->right;
    if (rect->bottom > total->bottom)
        total->bottom = rect->bottom;
}

static bool find_cast(uint32_t part, const char *name, bool need_shown, NovaRect *rect)
{
    uint32_t count, names;
    if (!nova_layout_part_shown(part) || !cast_section(part, &count, &names) || !names)
        return false;
    for (uint32_t i = 0; i < count; ++i)
        if (!strcmp(cast_name(names, i), name))
            return cast_rect(part, i, need_shown, rect);
    return false;
}

bool nova_layout_cast(uint32_t part, const char *name, NovaRect *rect)
{
    return find_cast(part, name, true, rect);
}

bool nova_layout_cast_placed(uint32_t part, const char *name, NovaRect *rect)
{
    return find_cast(part, name, false, rect);
}

bool nova_layout_has_cast(uint32_t part, const char *name)
{
    uint32_t count, names;
    if (!nova_layout_part_shown(part) || !cast_section(part, &count, &names) || !names)
        return false;
    for (uint32_t i = 0; i < count; ++i)
        if (!strcmp(cast_name(names, i), name))
            return true;
    return false;
}

int nova_layout_cast_pattern(uint32_t part, const char *name)
{
    uint32_t count, names;
    if (!nova_layout_part_shown(part) || !cast_section(part, &count, &names) || !names)
        return -1;
    for (uint32_t i = 0; i < count; ++i)
        if (!strcmp(cast_name(names, i), name)) {
            const uint32_t cast = RD32(part + PART_CASTS) + i * CAST_SIZE;
            return RD32(cast + 0xb4u) ? (int)RD32(cast + 0x3cu) : -1;
        }
    return -1;
}

bool nova_layout_casts(uint32_t part, const char *prefix, NovaRect *rect)
{
    uint32_t count, names;
    const uint32_t section = nova_layout_part_shown(part) ? cast_section(part, &count, &names) : 0;
    if (!section || !names)
        return false;
    const size_t length = strlen(prefix);
    bool any = false;
    for (uint32_t i = 0; i < count; ++i) {
        NovaRect cast;
        if (!strncmp(cast_name(names, i), prefix, length) && cast_rect(part, i, true, &cast))
            nova_layout_include(rect, &cast, &any);
    }
    return any;
}

bool nova_layout_area(uint32_t part, NovaRect *rect)
{
    // The touch cast is usually an invisible zone, so its own visibility does not matter.
    if (find_cast(part, "Cast_touch", false, rect))
        return true;
    uint32_t count, names;
    const uint32_t section = nova_layout_part_shown(part) ? cast_section(part, &count, &names) : 0;
    if (!section)
        return false;
    bool any = false;
    for (uint32_t i = 0; i < count; ++i) {
        NovaRect cast;
        if (cast_rect(part, i, true, &cast) &&
            !(cast.left <= 0.0f && cast.top <= 0.0f && cast.right >= 960.0f && cast.bottom >= 544.0f))
            nova_layout_include(rect, &cast, &any);
    }
    return any;
}

bool nova_layout_inside(const NovaRect *rect, float x, float y)
{
    return x >= rect->left && x < rect->right && y >= rect->top && y < rect->bottom;
}

bool nova_widget_named(uint32_t widget, const char *name)
{
    const uint32_t length = RD32(widget + 0x88u), capacity = RD32(widget + 0x8cu);
    if (length != strlen(name) || length > 64u || capacity < length)
        return false;
    const uint32_t text = capacity < 16u ? widget + 0x78u : RD32(widget + 0x78u);
    return text && !memcmp(G(text), name, length);
}

void nova_layout_dump(void)
{
    const uint32_t manager = RD32(LAYOUT_MANAGER);
    if (!manager)
        return;
    fprintf(stderr, "nova-layout dump frame=%" PRIu64 "\n", display_frames());
    const uint32_t groups = RD32(manager + 0x28u), groups_end = RD32(manager + 0x2cu);
    if (!vector(groups, groups_end, GROUP_LIMIT))
        return;
    for (uint32_t g = groups; g < groups_end; g += 4u) {
        const uint32_t group = RD32(g);
        const uint32_t parts = group ? RD32(group + 4u) : 0, parts_end = group ? RD32(group + 8u) : 0;
        if (!vector(parts, parts_end, PART_LIMIT))
            continue;
        for (uint32_t p = parts; p < parts_end; p += 4u) {
            const uint32_t part = RD32(p);
            if (!nova_layout_part_shown(part))
                continue;
            uint32_t count = 0, names = 0;
            const uint32_t section = cast_section(part, &count, &names);
            fprintf(stderr, "nova-layout part group=%08" PRIx32 " id=%08" PRIx32 " node=%08" PRIx32 " key=%08" PRIx32
                    " casts=%u parent=%08" PRIx32 "\n", group, RD32(group + 0x1cu), part, RD32(part + PART_KEY),
                    count, RD32(part + 0x3c8u));
            for (uint32_t i = 0; section && i < count; ++i) {
                NovaRect rect;
                const uint32_t cast = RD32(part + PART_CASTS) + i * CAST_SIZE;
                if (!cast_rect(part, i, false, &rect))
                    continue;
                fprintf(stderr, "nova-layout cast node=%08" PRIx32 " index=%u name=%s type=%u shown=%u rect=%.1f,%.1f,%.1f,%.1f\n",
                        part, i, cast_name(names, i), cast_type(section, i), RD32(cast + 0xb4u), rect.left, rect.top,
                        rect.right, rect.bottom);
            }
        }
    }
}
