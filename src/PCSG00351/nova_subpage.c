#include "nova_subpage.h"
#include "nova_actions.h"
#include "nova_menu.h"
#include "nova_world.h"

#include "overlay.h"
#include "rt.h"
#include "settings.h"
#include <SDL3/SDL.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint64_t display_frames(void);

static pthread_mutex_t page_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint32_t object;
    uint64_t ready_frame;
    unsigned pending;
    int owned_key;
    uint32_t confirmed_page;
    NovaSubpalette status;
    uint32_t applied_object;
    uint32_t applied_page;
} input;

static struct {
    uint32_t owner;
    uint32_t palette;
    uint32_t page;
    uint64_t ready_frame;
    uint64_t press_frame;
    int key;
    int position;
    bool held;
    bool pressed;
} slot;
static uint32_t cancel_owner;
static uint64_t cancel_frame;

static void disarm_slot(void)
{
    if (slot.pressed) {
        cancel_owner = slot.owner;
        cancel_frame = display_frames();
    }
    slot.key = SDL_SCANCODE_UNKNOWN;
    slot.held = slot.pressed = false;
}

int nova_subpalette_enabled(void)
{
    return nova_world_enabled() || settings_int("nova_subpage_preview", 0) != 0;
}

static bool host_modal(void)
{
    return overlay_is_open() || overlay_game_paused() || overlay_dialog_active() ||
           (nova_world_enabled() && nova_menu_owns_input());
}

int nova_subslot_busy(void)
{
    pthread_mutex_lock(&page_lock);
    const bool busy = slot.key != SDL_SCANCODE_UNKNOWN;
    pthread_mutex_unlock(&page_lock);
    return busy;
}

static bool assignable(int scancode)
{
    if (scancode <= SDL_SCANCODE_UNKNOWN || scancode >= SDL_SCANCODE_COUNT
        || (scancode >= SDL_SCANCODE_F1 && scancode <= SDL_SCANCODE_F12)
        || (scancode >= SDL_SCANCODE_LCTRL && scancode <= SDL_SCANCODE_RGUI)
        || scancode == SDL_SCANCODE_ESCAPE || scancode == SDL_SCANCODE_TAB)
        return false;
    const char *name = SDL_GetScancodeName((SDL_Scancode)scancode);
    return name && *name;
}

int nova_subpage_binding(void)
{
    const int stored = settings_int("nova_subpage_scancode", SDL_SCANCODE_R);
    return assignable(stored) ? stored : SDL_SCANCODE_R;
}

int nova_subpage_bind(int scancode)
{
    if (!assignable(scancode) || (scancode >= SDL_SCANCODE_1 && scancode <= SDL_SCANCODE_5))
        return 0;
    if (nova_world_enabled() && nova_action_keyboard_used(scancode))
        return 0;
    char value[16];
    snprintf(value, sizeof value, "%d", scancode);
    settings_set_own("nova_subpage_scancode", value);
    settings_save();
    nova_subpage_invalidate();
    return 1;
}

void nova_subpage_invalidate(void)
{
    pthread_mutex_lock(&page_lock);
    input.object = 0;
    input.pending = 0;
    input.owned_key = SDL_SCANCODE_UNKNOWN;
    disarm_slot();
    slot.owner = 0;
    pthread_mutex_unlock(&page_lock);
}

int nova_subpage_snapshot(int *scancode)
{
    if (!nova_subpalette_enabled() || host_modal())
        return 0;
    pthread_mutex_lock(&page_lock);
    const bool valid = input.object && input.confirmed_page < 3 && display_frames() - input.ready_frame <= 1;
    const int visible = valid ? (int)input.confirmed_page + 1 : 0;
    pthread_mutex_unlock(&page_lock);
    if (visible)
        *scancode = nova_subpage_binding();
    return visible;
}

int nova_subpalette_status(NovaSubpalette *status)
{
    if (!nova_subpalette_enabled() || overlay_is_open() || overlay_dialog_active())
        return 0;
    pthread_mutex_lock(&page_lock);
    const bool valid = input.object && input.confirmed_page < 3 && display_frames() - input.ready_frame <= 2;
    const int page = valid ? (int)input.confirmed_page + 1 : 0;
    if (valid) {
        *status = input.status;
        // The cell a PC key or click is holding on this page, for the HUD's pressed state.
        const bool holding = slot.key != SDL_SCANCODE_UNKNOWN && (slot.held || slot.pressed) &&
                             slot.palette == input.object && slot.page == input.confirmed_page;
        status->held = holding && slot.position >= 1 && slot.position <= 10 ? slot.position : 0;
    }
    pthread_mutex_unlock(&page_lock);
    if (valid)
        status->scancode = nova_subpage_binding();
    return page;
}

int nova_subpage_click(void)
{
    if (!nova_subpalette_enabled() || host_modal())
        return 0;
    pthread_mutex_lock(&page_lock);
    const bool available = input.object && display_frames() - input.ready_frame <= 1;
    if (available && input.pending < 8)
        ++input.pending;
    pthread_mutex_unlock(&page_lock);
    return available;
}

int nova_subslot_click(int position, int down)
{
    const int mouse = -1;
    const bool active = nova_subpalette_enabled() && !host_modal();
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&page_lock);
    const bool context = slot.owner && slot.palette == input.object && slot.page == input.confirmed_page &&
                         frame - slot.ready_frame <= 1 && frame - input.ready_frame <= 1;
    bool consumed = slot.key == mouse;
    if (!down && consumed) {
        slot.held = false;
    } else if (down && active && context && position >= 1 && position <= 10) {
        consumed = true;
        if (slot.key == SDL_SCANCODE_UNKNOWN) {
            slot.key = mouse;
            slot.position = position;
            slot.held = true;
            slot.pressed = false;
        }
    }
    pthread_mutex_unlock(&page_lock);
    return consumed;
}

int nova_subpage_keyboard(int scancode, int down, int repeat)
{
    const int binding = nova_subpage_binding();
    const bool active = nova_subpalette_enabled() && !host_modal();
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&page_lock);
    bool consume = scancode == input.owned_key && input.owned_key != SDL_SCANCODE_UNKNOWN;
    if (!down && consume) {
        input.owned_key = SDL_SCANCODE_UNKNOWN;
    } else if (down && scancode == binding && !repeat && !consume && active && input.object
               && frame - input.ready_frame <= 1) {
        input.pending = input.pending < 8 ? input.pending + 1 : 0;
        input.owned_key = scancode;
        consume = true;
    }
    pthread_mutex_unlock(&page_lock);
    if (scancode == binding && getenv("NOVA_PC_SUBPAGE_KEYS_FRAME"))
        fprintf(stderr, "nova-subpage key frame=%" PRIu64 " scancode=%d down=%d repeat=%d consumed=%d\n",
                frame, scancode, down, repeat, consume);
    return consume;
}

int nova_subslot_keyboard(int scancode, int down, int repeat, int modifiers)
{
    const bool upper_row = scancode >= SDL_SCANCODE_F1 && scancode <= SDL_SCANCODE_F5;
    const bool lower_row = scancode >= SDL_SCANCODE_1 && scancode <= SDL_SCANCODE_5;
    if ((!upper_row && !lower_row) || !nova_subpalette_enabled())
        return 0;
    char mode[8];
    if (!strcmp(settings_str("input_mode", "auto", mode, sizeof mode), "pad"))
        return 0;

    const uint64_t frame = display_frames();
    const bool available = !host_modal() && !nova_blocking_modifiers(scancode, modifiers);
    pthread_mutex_lock(&page_lock);
    const bool context = slot.owner && slot.palette == input.object && slot.page == input.confirmed_page &&
                         frame - slot.ready_frame <= 1 && frame - input.ready_frame <= 1;
    const bool owned = scancode == slot.key;
    const bool consume = upper_row || owned || (available && context);
    if (!down && owned) {
        slot.held = false;
    } else if (down && !repeat && available && context && slot.key == SDL_SCANCODE_UNKNOWN) {
        slot.key = scancode;
        slot.position = upper_row ? scancode - SDL_SCANCODE_F1 + 6 : scancode - SDL_SCANCODE_1 + 1;
        slot.held = true;
        slot.pressed = false;
    }
    pthread_mutex_unlock(&page_lock);
    if (getenv("NOVA_PC_SUBSLOT_KEYS"))
        fprintf(stderr, "nova-subslot key frame=%" PRIu64 " scancode=%d down=%d repeat=%d consumed=%d\n",
                frame, scancode, down, repeat, consume);
    return consume;
}

int nova_subslot_action(Cpu *cpu)
{
    if (!nova_subpalette_enabled() || host_modal())
        return 0;
    const uint32_t owner = cpu->r[7];
    const uint64_t frame = display_frames();
    // At 8192bfb2, r4 is the stock subpalette gate and r8 is its PS TV slot (2..11).
    // The PC request supplies that register only for the two native R2 phases.
    const bool stock_ready = owner && cpu->r[4] == 1u;

    pthread_mutex_lock(&page_lock);
    const bool ready = stock_ready && input.object && input.confirmed_page < 3 && frame - input.ready_frame <= 1;
    const bool same = ready && owner == slot.owner && slot.palette == input.object &&
                      slot.page == input.confirmed_page && frame - slot.ready_frame <= 1;
    if (!same)
        disarm_slot();
    slot.owner = ready ? owner : 0;
    slot.palette = input.object;
    slot.page = input.confirmed_page;
    slot.ready_frame = frame;
    int phase = 0;
    int position = slot.position;
    unsigned page = slot.page;
    if (same && slot.key != SDL_SCANCODE_UNKNOWN && !(cpu->r[1] & 2u)) {
        if (!slot.pressed) {
            slot.pressed = true;
            slot.press_frame = frame;
            cpu->r[1] |= 2u;
            phase = 1;
        } else if (!slot.held && frame != slot.press_frame) {
            slot.key = SDL_SCANCODE_UNKNOWN;
            slot.pressed = false;
            phase = 2;
        }
        if (phase)
            cpu->r[8] = (uint32_t)position + 1u;
    }
    pthread_mutex_unlock(&page_lock);
    if (phase && (getenv("NOVA_PC_SUBSLOT_KEYS") || getenv("NOVA_PC_PLAYER_TRACE")))
        fprintf(stderr, "nova-subslot request frame=%" PRIu64 " page=%u slot=%d phase=%d\n",
                frame, page + 1u, position, phase);
    return phase == 2;
}

void nova_subslot_cancel_tick(Cpu *cpu)
{
    if (cpu->r[14] != 0x8192c4a3u)
        return;
    const uint32_t owner = cpu->r[0];
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&page_lock);
    if (slot.pressed && (host_modal() || frame - slot.ready_frame > 1))
        disarm_slot();
    const bool cancel = cancel_owner && cancel_owner == owner && frame - cancel_frame <= 4;
    if (cancel || frame - cancel_frame > 4)
        cancel_owner = 0;
    pthread_mutex_unlock(&page_lock);

    // The live HUD task handles 0x259 by sending its existing 0x258
    // cancellation and clearing the outstanding touch flag at +0x22b.
    if (!cancel || !RD8(owner + 0x22bu))
        return;
    const GuestFn construct = recomp_lookup(0x81877cd0u);
    const GuestFn notify = recomp_lookup(0x819354a2u);
    if (!construct || !notify)
        return;
    const uint32_t message = (cpu->r[13] - 64u) & ~7u;
    const uint32_t arguments = message - 24u;
    memset(G(arguments), 0, 64u + 24u);
    Cpu call = *cpu;
    call.r[13] = arguments;
    call.r[0] = message;
    call.r[1] = 10u;
    call.r[2] = 0x259u;
    call.r[3] = 0u;
    construct(&call);
    if (!call.stop) {
        call.r[0] = owner;
        call.r[1] = message;
        notify(&call);
    }
    if (call.stop)
        cpu->stop = call.stop;
    else if (getenv("NOVA_PC_SUBSLOT_TRACE"))
        fprintf(stderr, "nova-subslot cancel frame=%" PRIu64 " owner=%08" PRIx32 " pending=%u\n",
                frame, owner, RD8(owner + 0x22bu));
}

void nova_subslot_native(Cpu *cpu, int release)
{
    if (getenv("NOVA_PC_SUBSLOT_KEYS")) {
        const uint32_t msg = release ? cpu->r[13] + 0x1a8u : cpu->r[1];
        fprintf(stderr, "nova-subslot native frame=%" PRIu64 " code=%03" PRIx32 " slot=%" PRIu32 "\n",
                display_frames(), RD32(msg + 8), RD32(msg + 0x2c) - 1u);
    }
}

void nova_subslot_cancel_native(Cpu *cpu)
{
    if (getenv("NOVA_PC_SUBSLOT_TRACE"))
        fprintf(stderr, "nova-subslot native frame=%" PRIu64 " code=%03" PRIx32 "\n",
                display_frames(), cpu->r[2]);
}

static void push_test_key(uint32_t window, SDL_Scancode binding, bool down, bool repeat)
{
    SDL_Event event = {0};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.windowID = window;
    event.key.scancode = binding;
    event.key.key = SDL_GetKeyFromScancode(binding, SDL_KMOD_NONE, false);
    event.key.down = down;
    event.key.repeat = repeat;
    if (!SDL_PushEvent(&event))
        fprintf(stderr, "nova test SDL key event failed: %s\n", SDL_GetError());
}

static void subslot_test_keyboard(uint32_t window, uint64_t frame)
{
    const char *script = getenv("NOVA_PC_SUBSLOT_KEYS");
    if (!script)
        return;
    static size_t offset;
    while (script[offset]) {
        uint64_t at;
        int scancode, length = 0;
        char phase;
        if (sscanf(script + offset, "%" SCNu64 ":%d:%c%n", &at, &scancode, &phase, &length) != 3 || frame < at)
            return;
        push_test_key(window, (SDL_Scancode)scancode, phase != 'u', phase == 'r');
        offset += length;
        if (script[offset] == ',')
            ++offset;
    }
}

static void feed_test_keyboard(uint32_t window, uint64_t frame)
{
    static uint64_t next_poll;
    static long offset;
    const char *path = getenv("NOVA_PC_KEY_FEED");
    const uint64_t now = SDL_GetTicks();
    if (!path || now < next_poll)
        return;
    next_poll = now + 20;
    FILE *feed = fopen(path, "r");
    if (!feed)
        return;
    if (!fseek(feed, offset, SEEK_SET)) {
        char line[80];
        while (fgets(line, sizeof line, feed) && strchr(line, '\n')) {
            uint64_t at;
            int scancode, x, y;
            char phase;
            const bool pointer = sscanf(line, "%" SCNu64 ":%d:%d:%c", &at, &x, &y, &phase) == 4;
            const bool key = !pointer && sscanf(line, "%" SCNu64 ":%d:%c", &at, &scancode, &phase) == 3 &&
                             scancode > 0 && scancode < SDL_SCANCODE_COUNT && strchr("dur", phase);
            if ((pointer || key) && frame < at)
                break;
            if (pointer)
                nova_test_pointer(window, x, y, phase);
            else if (key)
                push_test_key(window, (SDL_Scancode)scancode, phase != 'u', phase == 'r');
            offset = ftell(feed);
        }
    }
    fclose(feed);
}

void nova_test_keyboard_window(uint32_t window)
{
    const uint64_t frame = display_frames();
    subslot_test_keyboard(window, frame);
    feed_test_keyboard(window, frame);
    const char *view_script = getenv("NOVA_PC_CAMERA_SWITCH_KEYS_FRAME");
    const char *script = view_script ? view_script : getenv("NOVA_PC_SUBPAGE_KEYS_FRAME");
    if (!script)
        return;
    static const struct { unsigned offset; bool down; bool repeat; } events[] = {
        {0, true, false}, {20, true, true}, {40, true, true}, {60, false, false},
        {80, true, false}, {84, false, false}, {140, true, false}, {144, false, false},
    };
    static unsigned next;
    const uint64_t start = strtoull(script, NULL, 10);
    while (next < sizeof events / sizeof *events && frame >= start + events[next].offset) {
        const SDL_Scancode binding = view_script ? SDL_SCANCODE_LCTRL : (SDL_Scancode)nova_subpage_binding();
        push_test_key(window, binding, events[next].down, events[next].repeat);
        ++next;
    }
}

static bool scripted_edge(uint64_t frame)
{
    const char *list = getenv("NOVA_PC_SUBPAGE_SCRIPT");
    while (list && *list) {
        char *end;
        uint64_t value = strtoull(list, &end, 10);
        if (list == end)
            return false;
        if (value == frame)
            return true;
        list = *end == ',' ? end + 1 : NULL;
    }
    return false;
}

void nova_subpage_gate(Cpu *cpu)
{
    if (cpu->r[0] || !nova_subpalette_enabled())
        return;
    pthread_mutex_lock(&page_lock);
    if (input.object == cpu->r[11]) {
        input.object = 0;
        input.pending = 0;
        disarm_slot();
    }
    pthread_mutex_unlock(&page_lock);
}

uint32_t nova_icon_from_string(uint32_t object)
{
    const unsigned length = RD32(object + 0x14u);
    if (length < 11u || length > 127u)
        return UINT32_MAX;
    const uint32_t string = RD32(object + 0x18u) >= 16u ? RD32(object + 4u) : object + 4u;
    if (!string)
        return UINT32_MAX;
    for (unsigned start = 0; start + 11u <= length; ++start) {
        if (memcmp(G(string + start), "ico", 3) != 0)
            continue;
        uint32_t icon = 0;
        for (unsigned i = 0; i < 8; ++i) {
            const unsigned digit = RD8(string + start + 3 + i);
            if (digit >= '0' && digit <= '9')
                icon = icon * 16u + digit - '0';
            else if (digit >= 'a' && digit <= 'f')
                icon = icon * 16u + digit - 'a' + 10u;
            else
                return UINT32_MAX;
        }
        return icon;
    }
    return UINT32_MAX;
}

void nova_subpage_action(Cpu *cpu)
{
    // The stock update has already tested its visibility/context gate at 8193d96a.
    // r11 is the Sub Palette Trigger, r4 its desired page, and r0 the forward action.
    const uint32_t object = cpu->r[11];
    const uint32_t requested = cpu->r[4];
    if (!object || RD32(object) != 0x8241bf8cu || requested >= 3)
        return;
    const uint64_t frame = display_frames();
    const bool scripted = getenv("NOVA_PC_SUBPAGE_SCRIPT") != NULL;
    const bool trace = scripted || getenv("NOVA_PC_SUBPAGE_KEYS_FRAME") != NULL;
    if ((!scripted && !nova_subpalette_enabled()) || host_modal())
        return;

    pthread_mutex_lock(&page_lock);
    const bool same_context = input.object == object && frame - input.ready_frame <= 1;
    const bool fresh_frame = !same_context || frame != input.ready_frame;
    if (!same_context)
        input.pending = 0;
    input.object = object;
    input.ready_frame = frame;
    input.confirmed_page = RD32(object + 0x78);
    input.status.occupied = 0;
    if (input.confirmed_page < 3) {
        const uint32_t cells = object + 0x388u + input.confirmed_page * 0x2a8u;
        // 8193d0c8, the stock per-frame cell update, hides the gauges while the player is in
        // the state 0x385 (81590c8c reads player +0x22a8).
        const uint32_t player = RD32(0x82493f9cu);
        const bool gauges = !player || RD32(player + 0x22a8u) != 0x385u;
        for (unsigned i = 0; i < 10; ++i) {
            const uint32_t cell = cells + i * 0x44u;
            const uint32_t entry = RD32(cell);
            const bool occupied = entry && entry != UINT32_MAX;
            const uint32_t kind = RD32(cell + 4u);
            if (occupied)
                input.status.occupied |= 1u << i;
            // The native HUD at 8193d132 writes this quantity for item cells.
            input.status.count[i] = occupied && kind == 1u ? (int32_t)RD32(cell + 8u) : -1;
            input.status.icon[i] = occupied ? nova_icon_from_string(cell + 0x20u) : UINT32_MAX;
            // Kind 4: the stock HUD shows (int)(+0x14 * 33.333 / 100) while +0x14 > 0.
            float timer;
            const uint32_t timer_bits = RD32(cell + 0x14u);
            memcpy(&timer, &timer_bits, sizeof timer);
            input.status.timer[i] = occupied && kind == 4u && timer > 0.0f && (int32_t)RD32(cell + 0x18u) >= 0
                                        ? (int32_t)(timer * 33.333332f / 100.0f) : -1;
            // Kinds 5 and 7: skill_Gage frame = value / 10, read as a 0..100 fill.
            float gauge = -1.0f;
            if (occupied && gauges && (kind == 5u || kind == 7u)) {
                const uint32_t bits = RD32(cell + (kind == 5u ? 0x0cu : 0x10u));
                memcpy(&gauge, &bits, sizeof gauge);
                if (!(gauge >= 0.0f))
                    gauge = 0.0f;
            }
            input.status.gauge[i] = gauge < 0.0f ? -1 : gauge > 100.0f ? 100 : (int32_t)gauge;
        }
        if (getenv("NOVA_PC_SUBSLOT_TRACE") && input.status.occupied) {
            static _Thread_local uint8_t last[10][0x20];
            for (unsigned i = 0; i < 10; ++i) {
                const uint32_t cell = cells + i * 0x44u;
                if (!(input.status.occupied & (1u << i)) || !memcmp(last[i], G(cell), sizeof last[i]))
                    continue;
                memcpy(last[i], G(cell), sizeof last[i]);
                fprintf(stderr, "nova-hud frame=%" PRIu64 " page=%u slot=%u id=%08" PRIx32 " kind=%u value=%u"
                        " state=%u timer=%d gauge=%d raw=",
                        frame, input.confirmed_page + 1u, i + 1u, RD32(cell), RD32(cell + 4u), RD32(cell + 8u),
                        RD8(cell + 0x1cu), input.status.timer[i], input.status.gauge[i]);
                for (unsigned b = 0; b < 0x20u; b += 4)
                    fprintf(stderr, "%08" PRIx32 "%s", RD32(cell + b), b + 4 < 0x20u ? " " : "\n");
            }
        }
    }
    bool accepted = false;
    if (fresh_frame && (input.pending || scripted_edge(frame))) {
        if (input.pending)
            --input.pending;
        if (!cpu->r[0]) {
            cpu->r[0] = 1;
            input.applied_object = object;
            input.applied_page = (requested + 1u) % 3u;
            accepted = true;
        }
    }
    pthread_mutex_unlock(&page_lock);
    if (trace && accepted)
        fprintf(stderr, "nova-subpage request frame=%" PRIu64 " object=%08" PRIx32 " from=%" PRIu32 " to=%" PRIu32 "\n",
                frame, object, requested + 1u, (requested + 1u) % 3u + 1u);
}

void nova_subpage_commit(Cpu *cpu)
{
    const uint32_t object = cpu->r[11];
    const uint32_t page = cpu->r[4];
    pthread_mutex_lock(&page_lock);
    if (input.object == object) {
        if (input.confirmed_page != page)
            disarm_slot();
        input.confirmed_page = page;
    }
    const bool matched = object == input.applied_object && page == input.applied_page;
    if (matched)
        input.applied_object = 0;
    pthread_mutex_unlock(&page_lock);
    if (matched && (getenv("NOVA_PC_SUBPAGE_SCRIPT") || getenv("NOVA_PC_SUBPAGE_KEYS_FRAME") || getenv("NOVA_PC_PLAYER_TRACE")))
        fprintf(stderr, "nova-subpage commit frame=%" PRIu64 " object=%08" PRIx32 " page=%" PRIu32 "\n",
                display_frames(), object, page + 1u);
}

void nova_subslot_trace(Cpu *cpu)
{
    if (!getenv("NOVA_PC_SUBSLOT_TRACE"))
        return;
    const uint32_t object = cpu->r[0];
    const uint32_t message = cpu->r[1];
    if (!object || !message || RD32(object) != 0x8241bf8cu || RD32(message + 4) != 10)
        return;
    const uint32_t code = RD32(message + 8);
    if (code < 0x270u || code > 0x298u || RD32(message + 12) != 0)
        return;
    fprintf(stderr, "nova-subslot frame=%" PRIu64 " object=%08" PRIx32 " page=%" PRIu32
            " code=%03" PRIx32 " lr=%08" PRIx32 "\n", display_frames(), object,
            RD32(object + 0x78) + 1u, code, cpu->r[14]);
}
