#include "nova_world.h"

#include "nova_camera.h"
#include "nova_actions.h"
#include "nova_menu.h"
#include "nova_subpage.h"
#include "nova_vita_hud.h"
#include "overlay.h"
#include "rt.h"
#include "settings.h"
#include <SDL3/SDL.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint64_t display_frames(void);
extern int overlay_nova_wheel_pause(int paused);

enum { WEAPON_SLOTS = 6 };
enum Session { SESSION_UNKNOWN, SESSION_SOLO, SESSION_COOP };
enum WheelState { WHEEL_CLOSED, WHEEL_REQUESTED, WHEEL_OPEN };

static pthread_mutex_t world_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint32_t trigger;
    uint32_t player;
    uint64_t frame;
    bool can_open;
    unsigned weapon_actions;
    uint32_t weapon_icons[4];
    SDL_Scancode tab_owned;
    bool toggle_wheel;
    bool click_owned;
    bool network_transition;
    enum Session session;
    enum WheelState wheel_state;
    NovaWheel wheel;
    int commit;
    int dispatch;
    bool stock_opening;
    uint64_t commit_frame;
    uint64_t radar_frame;
    bool radar_pending;
} world = {.commit = -1, .dispatch = -1};

static bool host_modal(void)
{
    return overlay_is_open() || overlay_dialog_active();
}

static bool probe_enabled(void)
{
    return getenv("NOVA_PC_WORLD_TEST") != NULL;
}

int nova_world_enabled(void)
{
    return settings_int("nova_pc_profile", 0) != 0;
}

static bool ready(uint64_t frame)
{
    return world.trigger && world.can_open && frame - world.frame <= 2 && !nova_menu_owns_input();
}

int nova_world_active(void)
{
    pthread_mutex_lock(&world_lock);
    const bool active = ready(display_frames());
    pthread_mutex_unlock(&world_lock);
    return active;
}

unsigned nova_world_weapon_actions(void)
{
    pthread_mutex_lock(&world_lock);
    const unsigned occupied = world.weapon_actions;
    pthread_mutex_unlock(&world_lock);
    return occupied;
}

unsigned nova_world_weapon_icons(uint32_t icons[4])
{
    pthread_mutex_lock(&world_lock);
    const unsigned occupied = world.weapon_actions;
    memcpy(icons, world.weapon_icons, sizeof world.weapon_icons);
    pthread_mutex_unlock(&world_lock);
    return occupied;
}

static void close_wheel(bool select)
{
    const int selected = world.wheel.selected;
    if (select && world.wheel_state == WHEEL_OPEN &&
        selected >= 0 && selected < WEAPON_SLOTS && selected != world.wheel.equipped) {
        world.commit = selected;
        world.commit_frame = display_frames();
    } else {
        world.commit = -1;
        world.stock_opening = false;
    }
    if (world.wheel_state == WHEEL_OPEN) {
        overlay_nova_wheel_pause(0);
        nova_camera_input_boundary();
        if (probe_enabled() || getenv("NOVA_PC_PLAYER_TRACE"))
            fprintf(stderr, "nova-world resume frame=%" PRIu64 " time=%" PRIu64 " commit=%d\n",
                    display_frames(), SDL_GetTicks(), world.commit);
    }
    world.wheel_state = WHEEL_CLOSED;
}

void nova_world_cancel(void)
{
    pthread_mutex_lock(&world_lock);
    close_wheel(false);
    world.tab_owned = SDL_SCANCODE_UNKNOWN;
    world.click_owned = world.radar_pending = false;
    pthread_mutex_unlock(&world_lock);
    nova_menu_cancel();
}

static void update_selection(float dx, float dy)
{
    float x = world.wheel.x + dx, y = world.wheel.y + dy;
    const float distance = hypotf(x, y);
    if (!isfinite(distance))
        return;
    if (distance > 104.0f) {
        x *= 104.0f / distance;
        y *= 104.0f / distance;
    }
    world.wheel.x = x;
    world.wheel.y = y;
    if (distance < 29.0f) {
        world.wheel.selected = -1;
        return;
    }
    const float sector = atan2f(x, -y) * (3.0f / 3.14159265f);
    if (world.wheel.selected < 0 || fabsf(remainderf(sector - world.wheel.selected, 6.0f)) > 37.0f / 60.0f)
        world.wheel.selected = (int)floorf(sector + 6.5f) % WEAPON_SLOTS;
}

int nova_world_event(const SDL_Event *event)
{
    const bool key_down = event->type == SDL_EVENT_KEY_DOWN;
    const bool key_up = event->type == SDL_EVENT_KEY_UP;
    const SDL_Scancode key = key_down || key_up ? event->key.scancode : SDL_SCANCODE_UNKNOWN;
    if (event->type == SDL_EVENT_WINDOW_FOCUS_LOST || event->type == SDL_EVENT_QUIT ||
        event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        nova_world_cancel();
        nova_actions_reset();
        return 0;
    }
    if (key_down && key == SDL_SCANCODE_F10)
        return 0;
    if (!nova_world_enabled() || host_modal())
        return 0;
    char mode[8];
    if (!strcmp(settings_str("input_mode", "auto", mode, sizeof mode), "pad"))
        return 0;

    pthread_mutex_lock(&world_lock);
    bool consumed = false;
    const uint64_t frame = display_frames();
    if (nova_action_matches(NOVA_WHEEL, key)) {
        if (key_down && !event->key.repeat && !world.tab_owned &&
            !nova_blocking_modifiers(key, event->key.mod)) {
            if (world.toggle_wheel && world.wheel_state != WHEEL_CLOSED) {
                world.tab_owned = key;
                close_wheel(false);
            } else if (ready(frame) && !overlay_game_paused() && !nova_actions_busy() && !nova_subslot_busy()) {
                world.tab_owned = key;
                world.toggle_wheel = settings_int("nova_wheel_toggle", 0) != 0;
                world.wheel_state = WHEEL_REQUESTED;
                world.session = SESSION_UNKNOWN;
                world.wheel.selected = -1;
                world.wheel.x = world.wheel.y = 0.0f;
            }
        }
        consumed = world.tab_owned == key || world.wheel_state != WHEEL_CLOSED;
        if (key_up && world.tab_owned == key) {
            world.tab_owned = SDL_SCANCODE_UNKNOWN;
            if (!world.toggle_wheel && world.wheel_state != WHEEL_CLOSED)
                close_wheel(true);
        }
    } else if (event->type == SDL_EVENT_MOUSE_BUTTON_UP && event->button.button == SDL_BUTTON_LEFT && world.click_owned) {
        world.click_owned = false;
        consumed = true;
    } else if (world.wheel_state != WHEEL_CLOSED) {
        consumed = true;
        if (event->type == SDL_EVENT_MOUSE_MOTION && world.wheel_state == WHEEL_OPEN) {
            if (event->motion.which != SDL_TOUCH_MOUSEID)
                update_selection(event->motion.xrel, event->motion.yrel);
        } else if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            if (event->button.which != SDL_TOUCH_MOUSEID && event->button.button == SDL_BUTTON_LEFT) {
                world.click_owned = true;
                close_wheel(true);
            } else if (event->button.button == SDL_BUTTON_RIGHT) {
                close_wheel(false);
            }
        } else if (key_down && !event->key.repeat) {
            if (key == SDL_SCANCODE_ESCAPE)
                close_wheel(false);
            else if (key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_KP_ENTER)
                close_wheel(true);
            else if (key == SDL_SCANCODE_LEFT || key == SDL_SCANCODE_RIGHT) {
                const int current = world.wheel.selected < 0 ? world.wheel.equipped : world.wheel.selected;
                const int step = key == SDL_SCANCODE_LEFT ? WEAPON_SLOTS - 1 : 1;
                world.wheel.selected = (current + step) % WEAPON_SLOTS;
            }
        }
    } else if (nova_action_matches(NOVA_MAP, key) && ready(frame)) {
        consumed = true;
        if (key_down && !event->key.repeat && !nova_blocking_modifiers(key, event->key.mod)) {
            world.radar_frame = frame;
            world.radar_pending = true;
        }
    }
    pthread_mutex_unlock(&world_lock);
    return consumed;
}

int nova_world_wheel(NovaWheel *snapshot)
{
    pthread_mutex_lock(&world_lock);
    const bool open = world.wheel_state == WHEEL_OPEN;
    if (open)
        *snapshot = world.wheel;
    pthread_mutex_unlock(&world_lock);
    return open;
}

static void probe_key(SDL_WindowID window, SDL_Scancode key, bool down)
{
    SDL_Event event = {0};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.windowID = window;
    event.key.scancode = key;
    event.key.key = SDL_GetKeyFromScancode(key, SDL_KMOD_NONE, false);
    event.key.down = down;
    SDL_PushEvent(&event);
}

static void probe_button(SDL_WindowID window, Uint8 button, bool down)
{
    SDL_Event event = {0};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.windowID = window;
    event.button.button = button;
    event.button.down = down;
    event.button.clicks = 1;
    SDL_PushEvent(&event);
}

// NOVA_PC_WORLD_TEST: comma-separated FRAME[WAY][SLOT] in real time (the wheel stops the frames). Tab goes
// down at FRAME; once the wheel is open the mouse moves to SLOT (default: the next occupied set after the
// equipped one), then 600 ms later WAY closes it: c (default) Tab up, k a left click then Tab up, e Esc,
// r a right click, f F10 (the pause overlay, closed again 400 ms later), l focus lost (gained again 400 ms
// later), x back to the centre and Tab up. Tab goes up last in every way.
void nova_world_test_window(SDL_WindowID window)
{
    const char *script = getenv("NOVA_PC_WORLD_TEST");
    if (!script)
        return;
    static size_t offset;
    static uint64_t requested, opened, closed;
    static char way = 'c';
    static int slot = -1;
    const uint64_t now = SDL_GetTicks(), frame = display_frames();
    const SDL_Scancode tab = (SDL_Scancode)nova_action_binding(NOVA_WHEEL);
    if (closed) {
        // F10 opened the pause overlay: close it again, then let Tab go.
        if (now - closed >= 400) {
            if (way == 'f') {
                probe_key(window, SDL_SCANCODE_F10, true);
                probe_key(window, SDL_SCANCODE_F10, false);
            } else if (way == 'l') {
                SDL_Event event = {0};
                event.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
                event.window.windowID = window;
                SDL_PushEvent(&event);
            }
            if (way != 'c' && way != 'x' && way != 'k')
                probe_key(window, tab, false);
            closed = 0;
        }
        return;
    }
    if (requested) {
        NovaWheel wheel = {0};
        if (!opened && nova_world_wheel(&wheel)) {
            opened = now;
            int next = slot >= 0 && slot < WEAPON_SLOTS ? slot : (wheel.equipped + 1) % WEAPON_SLOTS;
            if (slot < 0)
                for (int i = 1; i < WEAPON_SLOTS; ++i) {
                    const int candidate = (wheel.equipped + i) % WEAPON_SLOTS;
                    if (wheel.occupied & (1u << candidate)) {
                        next = candidate;
                        break;
                    }
                }
            fprintf(stderr, "nova-world probe open frame=%" PRIu64 " equipped=%d occupied=%02x target=%d way=%c\n",
                    frame, wheel.equipped, wheel.occupied, next, way);
            for (int i = 0; i < WEAPON_SLOTS; ++i)
                if (wheel.occupied & (1u << i))
                    fprintf(stderr, "nova-world probe set=%d type=%u name=%" PRIu32 "\n", i, wheel.weapon_type[i],
                            wheel.weapon_name[i]);
            const float angle = next * 6.2831853f / 6.0f;
            SDL_Event event = {0};
            event.type = SDL_EVENT_MOUSE_MOTION;
            event.motion.windowID = window;
            event.motion.xrel = 80.0f * sinf(angle);
            event.motion.yrel = -80.0f * cosf(angle);
            SDL_PushEvent(&event);
        }
        if (opened ? now - opened >= 600 : now - requested >= 300) {
            if (opened && nova_world_wheel(&wheel))
                fprintf(stderr, "nova-world probe close frame=%" PRIu64 " selected=%d way=%c\n", frame, wheel.selected, way);
            if (!opened || way == 'c') {
                probe_key(window, tab, false);
            } else if (way == 'x') {
                SDL_Event event = {0};
                event.type = SDL_EVENT_MOUSE_MOTION;
                event.motion.windowID = window;
                event.motion.xrel = -wheel.x;
                event.motion.yrel = -wheel.y;
                SDL_PushEvent(&event);
                probe_key(window, tab, false);
            } else if (way == 'k') {
                probe_button(window, SDL_BUTTON_LEFT, true);
                probe_button(window, SDL_BUTTON_LEFT, false);
                probe_key(window, tab, false);
            } else if (way == 'e') {
                probe_key(window, SDL_SCANCODE_ESCAPE, true);
                probe_key(window, SDL_SCANCODE_ESCAPE, false);
            } else if (way == 'r') {
                probe_button(window, SDL_BUTTON_RIGHT, true);
                probe_button(window, SDL_BUTTON_RIGHT, false);
            } else if (way == 'f') {
                probe_key(window, SDL_SCANCODE_F10, true);
                probe_key(window, SDL_SCANCODE_F10, false);
            } else if (way == 'l') {
                SDL_Event event = {0};
                event.type = SDL_EVENT_WINDOW_FOCUS_LOST;
                event.window.windowID = window;
                SDL_PushEvent(&event);
            }
            if (opened && way != 'c' && way != 'x' && way != 'k')
                closed = now;
            requested = opened = 0;
        }
        return;
    }
    if (!script[offset])
        return;
    char *end;
    const uint64_t at = strtoull(script + offset, &end, 10);
    if (end == script + offset || frame < at)
        return;
    way = *end >= 'a' && *end <= 'z' ? *end++ : 'c';
    slot = *end >= '0' && *end <= '5' ? *end++ - '0' : -1;
    offset = (size_t)(end - script) + (*end == ',');
    fprintf(stderr, "nova-world probe Tab frame=%" PRIu64 "\n", frame);
    probe_key(window, tab, true);
    requested = now;
}

static enum Session read_session(Cpu *cpu)
{
    const uint32_t flags = RD32(0x82493ef0u);
    const uint32_t save = RD32(0x82493eacu);
    const GuestFn flag_index = recomp_lookup(0x81703ce8u);
    if (!flags || !save || !flag_index)
        return SESSION_UNKNOWN;

    // Use the stock flag dictionary and its save-backed bit set. The temporary
    // string and return structure are below this thread's current guest stack.
    const uint32_t scratch = (cpu->r[13] - 64u) & ~7u;
    const uint32_t key = scratch + 16u;
    memset(G(scratch), 0, 64);
    memcpy(G(key + 4u), "SF_MultiPlay", sizeof "SF_MultiPlay");
    WR32(key + 0x14u, sizeof "SF_MultiPlay" - 1u);
    WR32(key + 0x18u, 15u);
    Cpu call = *cpu;
    call.r[13] = scratch;
    call.r[0] = scratch;
    call.r[1] = flags;
    call.r[2] = key;
    flag_index(&call);
    if (call.stop) {
        cpu->stop = call.stop;
        return SESSION_UNKNOWN;
    }
    const uint32_t index = RD32(scratch);
    if (index >= 4096 || !RD8(scratch + 4u))
        return SESSION_UNKNOWN;
    const uint32_t word = RD32(save + 0x3b23cu + (index / 32u) * 4u);
    return word & (1u << (index % 32u)) ? SESSION_COOP : SESSION_SOLO;
}

static uint32_t weapon_name(Cpu *cpu, uint32_t item)
{
    const GuestFn lookup = recomp_lookup(0x812dcb34u);
    if (!lookup || cpu->stop || !RD32(0x82493e74u))
        return 0;
    // The stock list reverses the four UID words before looking up the name.
    const uint32_t key = (cpu->r[13] - 8u) & ~7u;
    for (unsigned i = 0; i < 4; ++i)
        WR16(key + 2u * i, RD16(item + 2u * (3u - i)));
    Cpu call = *cpu;
    call.r[0] = call.r[13] = key;
    lookup(&call);
    if (call.stop)
        cpu->stop = call.stop;
    return call.stop ? 0 : call.r[0];
}

static unsigned read_weapon_icons(Cpu *cpu, uint32_t set, uint32_t icons[4])
{
    static _Thread_local struct { uint32_t key, icon; } cache[4];
    const uint32_t table = RD32(0x82493e64u);
    const GuestFn lookup = recomp_lookup(0x817aaab6u);
    unsigned assigned = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t key = RD32(set + 0x10u + i * 4u);
        if (key)
            assigned |= 1u << i;
        if (!key || !table || !lookup || cpu->stop) {
            icons[i] = UINT32_MAX;
            continue;
        }
        if (cache[i].key != key) {
            // Weapon Palette Control resolves these saved action IDs through
            // the same registry used to populate the native icon casts.
            Cpu call = *cpu;
            call.r[0] = table;
            call.r[1] = key;
            lookup(&call);
            if (call.stop)
                cpu->stop = call.stop;
            cache[i].key = key;
            cache[i].icon = !call.stop && call.r[0] ? nova_icon_from_string(call.r[0] + 0x38u) : UINT32_MAX;
        }
        icons[i] = cache[i].icon;
    }
    return assigned;
}

// Nova's own Basic Settings → Lock-on targeting: system.bin +0x144, 1 = Hold, 0 = Toggle, kept in
// the 0x180-byte system buffer at *(0x82493eac) + 0x8af14 (81423008). The PC profile starts players
// on Toggle once, on its first field frame; after that the game's own option and save decide.
static void nova_lock_default(void)
{
    static bool checked;
    if (checked)
        return;
    checked = true;
    if (settings_int("nova_lock_default_set", 0))
        return;
    const uint32_t base = RD32(0x82493eacu);
    if (!base)
        return;
    const uint32_t flag = base + 0x8af14u + 0x144u;
    const uint32_t previous = RD32(flag);
    if (previous > 1u)
        return;  // not the layout we know: leave the game's setting alone
    WR32(flag, 0);
    settings_set_own("nova_lock_default_set", "1");
    settings_save();
    fprintf(stderr, "nova-lock default toggle frame=%" PRIu64 " was=%u\n", display_frames(), previous);
}

void nova_world_tick(Cpu *cpu)
{
    // Every field frame on the game thread, also with the profile off: the stock palettes
    // follow the device and come back when the PC profile is switched off.
    nova_vita_hud_sync(cpu);
    if (cpu->stop || !nova_world_enabled())
        return;
    const uint32_t actor = cpu->r[0];
    if (!actor || RD32(actor) != 0x8241c470u)
        return;
    nova_lock_default();
    const uint32_t bindings = RD32(0x82493fc0u);
    const uint32_t input = RD32(0x82493f9cu);
    const uint64_t frame = display_frames();
    const unsigned equipped = input ? RD32(input + 0x6d8u) : WEAPON_SLOTS;
    const unsigned menu = RD32(actor + 8u);
    const bool allowed = input && equipped < WEAPON_SLOTS && bindings &&
                         RD8(actor + 0xc4u) && !host_modal();
    uint32_t icons[4] = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    const unsigned assigned = allowed && !menu ? read_weapon_icons(cpu, input + 0x458u + equipped * 0x28u, icons) : 0;

    pthread_mutex_lock(&world_lock);
    if (world.trigger && (world.trigger != actor || world.player != bindings || frame - world.frame > 2)) {
        close_wheel(false);
        world.session = SESSION_UNKNOWN;
    }
    if ((!allowed || menu) && world.wheel_state != WHEEL_CLOSED)
        close_wheel(false);
    world.trigger = actor;
    world.player = bindings;
    world.frame = frame;
    world.can_open = allowed && !menu;
    static int logged = -1;
    const int state = (int)(allowed ? 1u : 0u) | (int)(menu ? 2u : 0u);
    if (state != logged && getenv("NOVA_PC_INPUT_LOG")) {
        // Whether the field takes the player's input (allowed, actor +8 == 0): the log shows it beside
        // the windows the menu adapters saw.
        logged = state;
        fprintf(stderr, "nova-world frame=%" PRIu64 " allowed=%d actor_state=%u\n", frame, (int)allowed, menu);
    }
    memcpy(world.weapon_icons, icons, sizeof icons);
    world.weapon_actions = assigned;
    if (equipped < WEAPON_SLOTS)
        world.wheel.equipped = (int)equipped;
    const bool inspect_session = world.can_open && world.wheel_state == WHEEL_REQUESTED;
    pthread_mutex_unlock(&world_lock);
    if (probe_enabled()) {
        static _Thread_local int previous = -1;
        const int available = allowed && !menu;
        if (available != previous) {
            fprintf(stderr, "nova-world gate frame=%" PRIu64 " object=%08" PRIx32 " enabled=%d menu=%u equipped=%u\n",
                    frame, actor, allowed, menu, equipped);
            previous = available;
        }
    }
    if (!inspect_session)
        return;

    unsigned occupied = 0;
    unsigned types[WEAPON_SLOTS] = {0};
    uint32_t names[WEAPON_SLOTS] = {0};
    for (unsigned i = 0; i < WEAPON_SLOTS; ++i) {
        // The original selector reads the equipped reference's UID here.
        // A zero UID is Nova's selectable unarmed entry.
        const uint32_t item = input + 0x458u + i * 0x28u;
        const uint32_t high = RD32(item + 4u);
        if (high || RD32(item)) {
            occupied |= 1u << i;
            types[i] = high & 0xffffu;
            names[i] = weapon_name(cpu, item);
            if (probe_enabled())
                fprintf(stderr, "nova-world weapon frame=%" PRIu64 " slot=%u type=%u name=%" PRIu32 "\n",
                        frame, i, types[i], names[i]);
        }
    }
    const enum Session session = read_session(cpu);
    pthread_mutex_lock(&world_lock);
    if (world.wheel_state == WHEEL_REQUESTED) {
        world.session = session;
        world.wheel.occupied = occupied;
        memcpy(world.wheel.weapon_type, types, sizeof types);
        memcpy(world.wheel.weapon_name, names, sizeof names);
        if (session == SESSION_UNKNOWN || (world.network_transition && session == SESSION_SOLO))
            close_wheel(false);
    }
    pthread_mutex_unlock(&world_lock);
}

void nova_world_pause_boundary(Cpu *cpu)
{
    (void)cpu;
    if (!nova_world_enabled())
        return;
    pthread_mutex_lock(&world_lock);
    if (world.wheel_state == WHEEL_REQUESTED && ready(display_frames()) && world.session != SESSION_UNKNOWN) {
        const bool accepted = world.session == SESSION_COOP ||
                              (!world.network_transition && overlay_nova_wheel_pause(1));
        if (accepted) {
            world.wheel_state = WHEEL_OPEN;
            nova_camera_input_boundary();
            if (probe_enabled() || getenv("NOVA_PC_PLAYER_TRACE"))
                fprintf(stderr, "nova-world open frame=%" PRIu64 " time=%" PRIu64 " session=%d equipped=%d occupied=%02x\n",
                        display_frames(), SDL_GetTicks(), world.session, world.wheel.equipped, world.wheel.occupied);
        } else {
            close_wheel(false);
        }
    }
    pthread_mutex_unlock(&world_lock);
}

void nova_world_network_boundary(Cpu *cpu)
{
    (void)cpu;
    pthread_mutex_lock(&world_lock);
    close_wheel(false);
    world.network_transition = true;
    world.session = SESSION_UNKNOWN;
    pthread_mutex_unlock(&world_lock);
}

void nova_world_begin_equip(Cpu *cpu)
{
    if (!nova_world_enabled())
        return;
    pthread_mutex_lock(&world_lock);
    if (world.commit >= 0 && world.trigger == cpu->r[4] && ready(display_frames()) && !host_modal() &&
        display_frames() - world.commit_frame <= 2 && !overlay_game_paused()) {
        // The normal D-pad opener gives Nova its selector and confirmation context.
        cpu->r[0] = 1;
        world.stock_opening = true;
    }
    pthread_mutex_unlock(&world_lock);
}

void nova_world_confirm_equip(Cpu *cpu)
{
    if (!nova_world_enabled())
        return;
    pthread_mutex_lock(&world_lock);
    if (world.stock_opening && world.commit >= 0 && world.trigger == cpu->r[7] &&
        display_frames() - world.commit_frame <= 4 && !host_modal()) {
        cpu->r[4] = 1;
        world.dispatch = world.commit;
        world.commit = -1;
        world.stock_opening = false;
    }
    pthread_mutex_unlock(&world_lock);
}

void nova_world_equip_index(Cpu *cpu)
{
    pthread_mutex_lock(&world_lock);
    if (world.dispatch >= 0 && world.trigger == cpu->r[7]) {
        cpu->r[6] = (uint32_t)world.dispatch;
        if (probe_enabled() || getenv("NOVA_PC_PLAYER_TRACE"))
            fprintf(stderr, "nova-world equip frame=%" PRIu64 " slot=%u\n", display_frames(), cpu->r[6]);
        world.dispatch = -1;
    }
    pthread_mutex_unlock(&world_lock);
}

void nova_world_radar(Cpu *cpu)
{
    if (!nova_world_enabled())
        return;
    pthread_mutex_lock(&world_lock);
    if (world.radar_pending) {
        if (display_frames() - world.radar_frame <= 2 && ready(display_frames())) {
            cpu->r[1] |= 4u;
            if (probe_enabled() || getenv("NOVA_PC_PLAYER_TRACE"))
                fprintf(stderr, "nova-world radar frame=%" PRIu64 "\n", display_frames());
        }
        world.radar_pending = false;
    }
    pthread_mutex_unlock(&world_lock);
}
