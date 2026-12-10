#include "nova_vita_hud.h"

#include "nova_world.h"
#include "rt.h"
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The PC HUD replaces the stock Vita palettes, so in the PC profile with keyboard and mouse
// those layout parts stay hidden and come back as soon as a controller takes over:
//   obj_WeponPallet  the weapon palette circles (triangle / square)
//   obj_SubParts2    the sub palette: right column and bottom row, one part per page
// HP/PP, radar, target, messages and every other stock part keep their own behaviour.
// The game decides when each palette is shown; this module keeps what it asked for, applies
// "hidden" on top while the PC HUD owns the screen, and restores the request on a device change.

extern uint64_t display_frames(void);
extern int window_kbm_active(void);

enum {
    PART_VTABLE = 0x8241ad9cu,
    PART_SET_VISIBLE = 0x81916db0u,
    PART_VISIBLE = 0x430u,
    MAX_PARTS = 8,
};

static pthread_mutex_t hud_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint32_t part;
    uint8_t wanted;
    char kind;  // 'w' weapon palette, 's' sub palette page
} parts[MAX_PARTS];
static _Thread_local bool syncing;

static bool trace(void)
{
    return getenv("NOVA_PC_HUD_TRACE") != NULL;
}

// NOVA_PC_HUD_TEST=f1,f2,...: a headless run has no keyboard/mouse device, so the test flips
// the owner at each listed frame instead, starting from the real one.
static bool test_flips(void)
{
    const char *spec = getenv("NOVA_PC_HUD_TEST");
    if (!spec)
        return false;
    const uint64_t frame = display_frames();
    bool flipped = false;
    for (char *end; *spec; spec = *end ? end + 1 : end) {
        const unsigned long long at = strtoull(spec, &end, 10);
        if (end == spec)
            break;
        if (frame >= at)
            flipped = !flipped;
    }
    return flipped;
}

static bool pc_hud_owns_palettes(void)
{
    return nova_world_enabled() && (window_kbm_active() != 0) != test_flips();
}

static int find_part(uint32_t part)
{
    for (int i = 0; i < MAX_PARTS; ++i)
        if (parts[i].part == part)
            return i;
    return -1;
}

// 8191a9ae: the layout manager creates a part (r1 layout, r2 group, r3 part name).
void nova_vita_hud_create(Cpu *cpu)
{
    if (!trace() || !cpu->r[3])
        return;
    char name[64] = {0};
    strncpy(name, (const char *)G(cpu->r[3]), sizeof name - 1);
    fprintf(stderr, "nova-vita-hud create frame=%" PRIu64 " layout=%08" PRIx32 " name=%s caller=%08" PRIx32 "\n",
            display_frames(), cpu->r[1], name, cpu->r[14]);
}

// The stock HUD hides each palette part right after creating it, from two fixed call sites
// (manifest: weapon_palette_first_hide 8191e3f2, sub_palette_first_hide 8193e3c4).
static char palette_kind(uint32_t caller)
{
    return caller == 0x8191e3f7u ? 'w' : caller == 0x8193e3c9u ? 's' : 0;
}

// Called with hud_lock held.
static int remember_part(uint32_t part, char kind)
{
    int slot = find_part(part);
    if (slot < 0)
        slot = find_part(0);
    if (slot >= 0) {
        parts[slot].part = part;
        parts[slot].kind = kind;
    }
    return slot;
}

// 81917caa: the part destructor. A freed part is never touched again.
void nova_vita_hud_destroyed(Cpu *cpu)
{
    pthread_mutex_lock(&hud_lock);
    const int slot = find_part(cpu->r[0]);
    if (slot >= 0)
        parts[slot].part = 0;
    pthread_mutex_unlock(&hud_lock);
}

// 81916db0: SetVisible(r0 part, r1 visible). It also applies the value to the linked part
// at +0x3c8, so the forced value hides a palette's whole chain.
void nova_vita_hud_visible(Cpu *cpu)
{
    if (syncing)
        return;
    const uint32_t part = cpu->r[0];
    if (!part || RD32(part) != PART_VTABLE)
        return;
    const char kind = palette_kind(cpu->r[14]);
    pthread_mutex_lock(&hud_lock);
    int slot = find_part(part);
    if (slot < 0 && kind)
        slot = remember_part(part, kind);
    if (slot >= 0)
        parts[slot].wanted = (uint8_t)cpu->r[1];
    pthread_mutex_unlock(&hud_lock);
    if (slot < 0)
        return;
    if (kind && trace())
        fprintf(stderr, "nova-vita-hud palette frame=%" PRIu64 " part=%08" PRIx32 " kind=%c slot=%d\n",
                display_frames(), part, kind, slot);
    const bool hide = pc_hud_owns_palettes();
    if (trace())
        fprintf(stderr, "nova-vita-hud request frame=%" PRIu64 " part=%08" PRIx32 " wanted=%u shown=%u caller=%08" PRIx32 "\n",
                display_frames(), part, cpu->r[1] & 0xffu, hide ? 0u : cpu->r[1] & 0xffu, cpu->r[14]);
    if (hide)
        cpu->r[1] = 0;
}

// Once a frame on the game thread: bring each live palette to "hidden" while the PC HUD owns
// the screen, otherwise to what the game last asked for.
void nova_vita_hud_sync(Cpu *cpu)
{
    const GuestFn set_visible = recomp_lookup(PART_SET_VISIBLE);
    if (!set_visible)
        return;
    const bool hide = pc_hud_owns_palettes();
    for (int i = 0; i < MAX_PARTS; ++i) {
        pthread_mutex_lock(&hud_lock);
        const uint32_t part = parts[i].part;
        const unsigned target = hide ? 0u : parts[i].wanted;
        pthread_mutex_unlock(&hud_lock);
        if (!part || RD32(part) != PART_VTABLE || RD8(part + PART_VISIBLE) == target)
            continue;
        Cpu call = *cpu;
        call.r[0] = part;
        call.r[1] = target;
        syncing = true;
        set_visible(&call);
        syncing = false;
        if (call.stop) {
            cpu->stop = call.stop;
            return;
        }
        if (trace())
            fprintf(stderr, "nova-vita-hud sync frame=%" PRIu64 " part=%08" PRIx32 " shown=%u\n",
                    display_frames(), part, target);
    }
}
