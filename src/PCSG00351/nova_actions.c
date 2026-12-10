#include "nova_actions.h"

#include "nova_camera.h"
#include "nova_menu.h"
#include "nova_player.h"
#include "nova_subpage.h"
#include "nova_world.h"
#include "overlay.h"
#include "settings.h"
#include <SDL3/SDL.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct {
    const char *setting;
    const char *label;
    SDL_Scancode key;
} actions[NOVA_ACTION_COUNT] = {
    [NOVA_WEAPON_1] = {"nova_bind_weapon_1", "Weapon slot 1", SDL_SCANCODE_UNKNOWN},
    [NOVA_WEAPON_2] = {"nova_bind_weapon_2", "Weapon slot 2", SDL_SCANCODE_UNKNOWN},
    [NOVA_WEAPON_3] = {"nova_bind_weapon_3", "Weapon slot 3", SDL_SCANCODE_Q},
    [NOVA_WEAPON_4] = {"nova_bind_weapon_4", "Weapon slot 4", SDL_SCANCODE_E},
    [NOVA_JUMP] = {"nova_bind_jump", "Jump", SDL_SCANCODE_SPACE},
    [NOVA_DODGE] = {"nova_bind_dodge", "Dodge", SDL_SCANCODE_LSHIFT},
    [NOVA_ACCESS] = {"nova_bind_access", "Interact", SDL_SCANCODE_F},
    [NOVA_AUTORUN] = {"nova_bind_autorun", "Autorun", SDL_SCANCODE_G},
    [NOVA_LOCK] = {"nova_bind_lock", "Target lock", SDL_SCANCODE_UNKNOWN},  // MMB; one action, one key
    [NOVA_MENU] = {"nova_bind_menu", "Game menu / back", SDL_SCANCODE_ESCAPE},
    [NOVA_MOVE_FORWARD] = {"nova_bind_move_forward", "Move forward", SDL_SCANCODE_W},
    [NOVA_MOVE_LEFT] = {"nova_bind_move_left", "Move left", SDL_SCANCODE_A},
    [NOVA_MOVE_BACK] = {"nova_bind_move_back", "Move back", SDL_SCANCODE_S},
    [NOVA_MOVE_RIGHT] = {"nova_bind_move_right", "Move right", SDL_SCANCODE_D},
    [NOVA_VIEW] = {"nova_bind_view", "Normal / TPS view", SDL_SCANCODE_LCTRL},
    [NOVA_CENTER] = {"nova_bind_center", "Center camera", SDL_SCANCODE_V},
    [NOVA_MAP] = {"nova_bind_map", "Map", SDL_SCANCODE_M},
    [NOVA_WHEEL] = {"nova_bind_wheel", "Weapon wheel", SDL_SCANCODE_TAB},
    [NOVA_INVENTORY] = {"nova_bind_inventory", "Inventory", SDL_SCANCODE_I},
    [NOVA_EQUIPMENT] = {"nova_bind_equipment", "Equipment", SDL_SCANCODE_P},
    [NOVA_JOURNAL] = {"nova_bind_journal", "Story summary", SDL_SCANCODE_J},
    [NOVA_STATUS] = {"nova_bind_status", "Status", SDL_SCANCODE_K},
};

enum {
    PAD_SELECT = 0x0001, PAD_START = 0x0008,
    PAD_L = 0x0100, PAD_R = 0x0200, PAD_L1 = 0x0400, PAD_R1 = 0x0800,
    PAD_TRIANGLE = 0x1000, PAD_CIRCLE = 0x2000, PAD_CROSS = 0x4000, PAD_SQUARE = 0x8000,
    PAD_UP = 0x0010, PAD_RIGHT = 0x0020, PAD_DOWN = 0x0040, PAD_LEFT = 0x0080
};

// The menus' own keys: one physical key per menu button. W/A/S/D walk
// lists as the D-pad, Q/E are L/R (tabs and pages), R is Triangle, F Square and Tab SELECT; Enter and Esc
// confirm and go back (menu_confirm, NOVA_MENU). In the menus the arrows, Space, C and any other key Recomp
// binds to a pad button press nothing. The world keeps its own bindings: the scheme acts outside it only.
static const struct {
    SDL_Scancode key;
    uint32_t button;
} menu_keys[] = {
    {SDL_SCANCODE_W, PAD_UP}, {SDL_SCANCODE_A, PAD_LEFT}, {SDL_SCANCODE_S, PAD_DOWN}, {SDL_SCANCODE_D, PAD_RIGHT},
    {SDL_SCANCODE_Q, PAD_L}, {SDL_SCANCODE_E, PAD_R}, {SDL_SCANCODE_R, PAD_TRIANGLE}, {SDL_SCANCODE_F, PAD_SQUARE},
    {SDL_SCANCODE_TAB, PAD_SELECT},
};
enum { MENU_KEY_FREE, MENU_KEY_HELD, MENU_KEY_SPENT };
static unsigned char menu_key_state[SDL_SCANCODE_COUNT];  // a key the menus took: its release is theirs
static atomic_uint menu_buttons;

static SDL_Scancode owner[SDL_SCANCODE_COUNT];
static bool active_key[SDL_SCANCODE_COUNT];
static unsigned key_count[NOVA_VIEW];
static unsigned keyboard_actions;
static unsigned mouse_actions;
static unsigned mouse_owner;
static int hud_action = -1;
static int weapon_side = -1;
static bool previous_world;
static bool menu_back;
static atomic_bool menu_cancel;   // Esc outside the world: the menu's back button
static SDL_Scancode confirm_key;   // the Enter held as ○ outside the world
static atomic_bool menu_confirm;
static atomic_uint held_actions;
static atomic_uint_fast64_t interaction_frame;
static atomic_bool native_weapons;
extern uint64_t display_frames(void);
static atomic_int movie_decoders;  // the video decoders the game holds (video.c, via build.py)
static atomic_bool movie_click;   // the left button held down outside the world

void nova_movie_decoder(int change)
{
    const int now = atomic_fetch_add_explicit(&movie_decoders, change, memory_order_acq_rel) + change;
    if (getenv("NOVA_PC_INPUT_LOG"))
        fprintf(stderr, "nova-movie frame=%llu decoders=%d\n", (unsigned long long)display_frames(), now);
}

// The logos and the opening are movies, and Nova skips them with SELECT alone (Tab in the menu scheme).
// While one plays, Esc, Enter and the left button press SELECT as well.
static bool movie_playing(void)
{
    return atomic_load_explicit(&movie_decoders, memory_order_acquire) > 0;
}

static const struct {
    const char *key;
    int value, minimum, maximum;
} profile_settings[] = {
    {"nova_subpage_scancode", SDL_SCANCODE_R, 1, SDL_SCANCODE_COUNT - 1},
    {"nova_wheel_toggle", 0, 0, 1},
    {"nova_hud_scale", 100, 75, 150},
    {"nova_normal_gain", 100, 25, 400}, {"nova_tps_gain", 100, 25, 400},
    {"nova_yaw_gain", 100, 25, 400}, {"nova_pitch_gain", 100, 25, 400},
    {"nova_invert_x", 0, 0, 1}, {"nova_invert_y", 0, 0, 1},
};
enum { PROFILE_SETTINGS = sizeof profile_settings / sizeof profile_settings[0] };
static const char profile_format[] = "nova-controls=2\n";
static const char old_profile_format[] = "nova-controls=1\n";

static bool reserved(SDL_Scancode key, int page)
{
    return (key >= SDL_SCANCODE_F1 && key <= SDL_SCANCODE_F12) ||
           (key >= SDL_SCANCODE_1 && key <= SDL_SCANCODE_5) || key == page;
}

static const char *binding_setting(int action, bool alternate, char name[48])
{
    if (!alternate)
        return actions[action].setting;
    snprintf(name, 48, "nova_alt_%s", actions[action].setting + sizeof "nova_bind_" - 1);
    return name;
}

static SDL_Scancode bound_key(int action, bool alternate)
{
    char name[48];
    const SDL_Scancode initial = alternate ? SDL_SCANCODE_UNKNOWN : actions[action].key;
    const int value = settings_int(binding_setting(action, alternate, name), initial);
    if (value < SDL_SCANCODE_UNKNOWN || value >= SDL_SCANCODE_COUNT ||
        reserved((SDL_Scancode)value, nova_subpage_binding()) || (value == SDL_SCANCODE_ESCAPE && action != NOVA_MENU) ||
        (value == SDL_SCANCODE_TAB && action != NOVA_WHEEL))
        return initial;
    return (SDL_Scancode)value;
}

int nova_action_binding(int action)
{
    return action >= 0 && action < NOVA_ACTION_COUNT ? bound_key(action, false) : SDL_SCANCODE_UNKNOWN;
}

int nova_action_matches(int action, int scancode)
{
    return action >= 0 && action < NOVA_ACTION_COUNT && scancode != SDL_SCANCODE_UNKNOWN &&
           (bound_key(action, false) == scancode || bound_key(action, true) == scancode);
}

const char *nova_action_label(int action)
{
    return action >= 0 && action < NOVA_ACTION_COUNT ? actions[action].label : "";
}

// HUD and settings labels name the physical key in Latin letters. The OS layout
// (a non-Latin one, for example) must not change them, so SDL_GetKeyName is not used here.
static const char *const keycap_names[SDL_SCANCODE_COUNT] = {
    [SDL_SCANCODE_A] = "A", [SDL_SCANCODE_B] = "B", [SDL_SCANCODE_C] = "C", [SDL_SCANCODE_D] = "D",
    [SDL_SCANCODE_E] = "E", [SDL_SCANCODE_F] = "F", [SDL_SCANCODE_G] = "G", [SDL_SCANCODE_H] = "H",
    [SDL_SCANCODE_I] = "I", [SDL_SCANCODE_J] = "J", [SDL_SCANCODE_K] = "K", [SDL_SCANCODE_L] = "L",
    [SDL_SCANCODE_M] = "M", [SDL_SCANCODE_N] = "N", [SDL_SCANCODE_O] = "O", [SDL_SCANCODE_P] = "P",
    [SDL_SCANCODE_Q] = "Q", [SDL_SCANCODE_R] = "R", [SDL_SCANCODE_S] = "S", [SDL_SCANCODE_T] = "T",
    [SDL_SCANCODE_U] = "U", [SDL_SCANCODE_V] = "V", [SDL_SCANCODE_W] = "W", [SDL_SCANCODE_X] = "X",
    [SDL_SCANCODE_Y] = "Y", [SDL_SCANCODE_Z] = "Z",
    [SDL_SCANCODE_1] = "1", [SDL_SCANCODE_2] = "2", [SDL_SCANCODE_3] = "3", [SDL_SCANCODE_4] = "4",
    [SDL_SCANCODE_5] = "5", [SDL_SCANCODE_6] = "6", [SDL_SCANCODE_7] = "7", [SDL_SCANCODE_8] = "8",
    [SDL_SCANCODE_9] = "9", [SDL_SCANCODE_0] = "0",
    [SDL_SCANCODE_RETURN] = "Enter", [SDL_SCANCODE_ESCAPE] = "Esc", [SDL_SCANCODE_BACKSPACE] = "Backspace",
    [SDL_SCANCODE_TAB] = "Tab", [SDL_SCANCODE_SPACE] = "Space", [SDL_SCANCODE_MINUS] = "-",
    [SDL_SCANCODE_EQUALS] = "=", [SDL_SCANCODE_LEFTBRACKET] = "[", [SDL_SCANCODE_RIGHTBRACKET] = "]",
    [SDL_SCANCODE_BACKSLASH] = "\\", [SDL_SCANCODE_NONUSHASH] = "#", [SDL_SCANCODE_SEMICOLON] = ";",
    [SDL_SCANCODE_APOSTROPHE] = "'", [SDL_SCANCODE_GRAVE] = "`", [SDL_SCANCODE_COMMA] = ",",
    [SDL_SCANCODE_PERIOD] = ".", [SDL_SCANCODE_SLASH] = "/", [SDL_SCANCODE_CAPSLOCK] = "Caps",
    [SDL_SCANCODE_F1] = "F1", [SDL_SCANCODE_F2] = "F2", [SDL_SCANCODE_F3] = "F3", [SDL_SCANCODE_F4] = "F4",
    [SDL_SCANCODE_F5] = "F5", [SDL_SCANCODE_F6] = "F6", [SDL_SCANCODE_F7] = "F7", [SDL_SCANCODE_F8] = "F8",
    [SDL_SCANCODE_F9] = "F9", [SDL_SCANCODE_F10] = "F10", [SDL_SCANCODE_F11] = "F11", [SDL_SCANCODE_F12] = "F12",
    [SDL_SCANCODE_INSERT] = "Ins", [SDL_SCANCODE_HOME] = "Home", [SDL_SCANCODE_PAGEUP] = "PgUp",
    [SDL_SCANCODE_DELETE] = "Del", [SDL_SCANCODE_END] = "End", [SDL_SCANCODE_PAGEDOWN] = "PgDn",
    [SDL_SCANCODE_RIGHT] = "Right", [SDL_SCANCODE_LEFT] = "Left", [SDL_SCANCODE_DOWN] = "Down",
    [SDL_SCANCODE_UP] = "Up",
    [SDL_SCANCODE_KP_DIVIDE] = "Num /", [SDL_SCANCODE_KP_MULTIPLY] = "Num *", [SDL_SCANCODE_KP_MINUS] = "Num -",
    [SDL_SCANCODE_KP_PLUS] = "Num +", [SDL_SCANCODE_KP_ENTER] = "Num Enter", [SDL_SCANCODE_KP_1] = "Num 1",
    [SDL_SCANCODE_KP_2] = "Num 2", [SDL_SCANCODE_KP_3] = "Num 3", [SDL_SCANCODE_KP_4] = "Num 4",
    [SDL_SCANCODE_KP_5] = "Num 5", [SDL_SCANCODE_KP_6] = "Num 6", [SDL_SCANCODE_KP_7] = "Num 7",
    [SDL_SCANCODE_KP_8] = "Num 8", [SDL_SCANCODE_KP_9] = "Num 9", [SDL_SCANCODE_KP_0] = "Num 0",
    [SDL_SCANCODE_KP_PERIOD] = "Num .", [SDL_SCANCODE_NONUSBACKSLASH] = "\\",
    [SDL_SCANCODE_LCTRL] = "Ctrl", [SDL_SCANCODE_LSHIFT] = "Shift", [SDL_SCANCODE_LALT] = "Alt",
    [SDL_SCANCODE_RCTRL] = "RCtrl", [SDL_SCANCODE_RSHIFT] = "RShift", [SDL_SCANCODE_RALT] = "RAlt",
};

const char *nova_keycap(int scancode)
{
    if (scancode <= SDL_SCANCODE_UNKNOWN || scancode >= SDL_SCANCODE_COUNT)
        return "";
    const char *name = keycap_names[scancode];
    if (name)
        return name;
    // SDL scancode names are fixed US-layout names and never follow the OS layout.
    name = SDL_GetScancodeName((SDL_Scancode)scancode);
    return name && *name ? name : "?";
}

const char *nova_action_key(int action)
{
    if (action < 0 || action >= NOVA_ACTION_COUNT)
        return "";
    const SDL_Scancode key = bound_key(action, false);
    if (key != SDL_SCANCODE_UNKNOWN)
        return nova_keycap(key);
    return action == NOVA_WEAPON_1 ? "LMB" : action == NOVA_WEAPON_2 ? "RMB" : "Unassigned";
}

const char *nova_alternate_key(int action)
{
    if (action < 0 || action >= NOVA_ACTION_COUNT)
        return "";
    const SDL_Scancode key = bound_key(action, true);
    return key == SDL_SCANCODE_UNKNOWN ? "Unassigned" : nova_keycap(key);
}

int nova_action_keyboard_used(int scancode)
{
    for (int i = 0; i < NOVA_ACTION_COUNT; ++i)
        if (nova_action_matches(i, scancode))
            return 1;
    return 0;
}

static bool assignable(int action, int scancode, int page)
{
    return action >= 0 && action < NOVA_ACTION_COUNT && scancode > SDL_SCANCODE_UNKNOWN &&
           scancode < SDL_SCANCODE_COUNT && !reserved((SDL_Scancode)scancode, page) &&
           (scancode != SDL_SCANCODE_ESCAPE || action == NOVA_MENU) &&
           (scancode != SDL_SCANCODE_TAB || action == NOVA_WHEEL);
}

static void save_number(const char *key, int number)
{
    char value[16];
    snprintf(value, sizeof value, "%d", number);
    settings_set_own(key, value);
}

static void set_binding(int action, bool alternate, int scancode)
{
    char name[48];
    save_number(binding_setting(action, alternate, name), scancode);
}

int nova_action_bind(int action, int alternate, int scancode)
{
    if (action < 0 || action >= NOVA_ACTION_COUNT ||
        (scancode != SDL_SCANCODE_UNKNOWN && !assignable(action, scancode, nova_subpage_binding())))
        return 0;
    if (scancode != SDL_SCANCODE_UNKNOWN) {
        for (int i = 0; i < NOVA_ACTION_COUNT; ++i)
            for (int a = 0; a < 2; ++a)
                if ((i != action || a != alternate) && bound_key(i, a != 0) == scancode)
                    return -(2 * i + a + 1);
    }
    set_binding(action, alternate != 0, scancode);
    settings_save();
    nova_actions_reset();
    return 1;
}

int nova_action_swap(int first, int first_alternate, int second, int second_alternate)
{
    if (first < 0 || first >= NOVA_ACTION_COUNT || second < 0 || second >= NOVA_ACTION_COUNT ||
        (first == second && first_alternate == second_alternate))
        return 0;
    const int first_key = bound_key(first, first_alternate != 0);
    const int second_key = bound_key(second, second_alternate != 0);
    const int page = nova_subpage_binding();
    if ((second_key && !assignable(first, second_key, page)) || (first_key && !assignable(second, first_key, page)))
        return 0;
    set_binding(first, first_alternate != 0, second_key);
    set_binding(second, second_alternate != 0, first_key);
    settings_save();
    nova_actions_reset();
    return 1;
}

static void apply_profile(const int bindings[NOVA_ACTION_COUNT], const int alternatives[NOVA_ACTION_COUNT],
                          const int values[PROFILE_SETTINGS])
{
    for (int action = 0; action < NOVA_ACTION_COUNT; ++action) {
        set_binding(action, false, bindings[action]);
        set_binding(action, true, alternatives[action]);
    }
    for (int i = 0; i < PROFILE_SETTINGS; ++i)
        save_number(profile_settings[i].key, values[i]);
    settings_save();
    nova_actions_reset();
    nova_camera_input_boundary();
    nova_subpage_invalidate();
}

void nova_profile_reset(void)
{
    int bindings[NOVA_ACTION_COUNT], values[PROFILE_SETTINGS];
    for (int action = 0; action < NOVA_ACTION_COUNT; ++action)
        bindings[action] = actions[action].key;
    for (int i = 0; i < PROFILE_SETTINGS; ++i)
        values[i] = profile_settings[i].value;
    const int alternatives[NOVA_ACTION_COUNT] = {0};
    apply_profile(bindings, alternatives, values);
}

int nova_profile_export(const char *path)
{
    SDL_IOStream *file = SDL_IOFromFile(path, "wbx");
    if (!file)
        return 0;
    bool ok = SDL_IOprintf(file, "%s", profile_format) > 0;
    for (int action = 0; action < NOVA_ACTION_COUNT && ok; ++action)
        ok = SDL_IOprintf(file, "%s=%d\n", actions[action].setting, bound_key(action, false)) > 0;
    for (int action = 0; action < NOVA_ACTION_COUNT && ok; ++action) {
        char name[48];
        ok = SDL_IOprintf(file, "%s=%d\n", binding_setting(action, true, name), bound_key(action, true)) > 0;
    }
    for (int i = 0; i < PROFILE_SETTINGS && ok; ++i) {
        const char *key = profile_settings[i].key;
        const int default_value = strcmp(key, "nova_invert_y") ? profile_settings[i].value : settings_int("mouse_invert", 0);
        int value = i == 0 ? nova_subpage_binding() : settings_int(key, default_value);
        if (value < profile_settings[i].minimum)
            value = profile_settings[i].minimum;
        if (value > profile_settings[i].maximum)
            value = profile_settings[i].maximum;
        ok = SDL_IOprintf(file, "%s=%d\n", key, value) > 0;
    }
    ok = SDL_CloseIO(file) && ok;
    if (!ok)
        SDL_RemovePath(path);
    return ok;
}

static bool read_number(const char **cursor, const char *key, int low, int high, int *out)
{
    const size_t length = strlen(key);
    const char *start = *cursor;
    if (strncmp(start, key, length) || start[length] != '=')
        return false;
    char *end;
    errno = 0;
    const long number = strtol(start + length + 1, &end, 10);
    if (end == start + length + 1 || errno || number < low || number > high)
        return false;
    if (*end == '\r')
        ++end;
    if (*end != '\n')
        return false;
    *out = (int)number;
    *cursor = end + 1;
    return true;
}

int nova_profile_import(const char *path)
{
    char text[2048];
    SDL_IOStream *file = SDL_IOFromFile(path, "rb");
    if (!file)
        return 0;
    const Sint64 bytes = SDL_GetIOSize(file);
    const bool ok = bytes > 0 && bytes < (Sint64)sizeof text &&
                    SDL_ReadIO(file, text, (size_t)bytes) == (size_t)bytes;
    SDL_CloseIO(file);
    if (!ok)
        return 0;
    text[bytes] = 0;
    const bool old = !strncmp(text, old_profile_format, sizeof old_profile_format - 2);
    if (!old && strncmp(text, profile_format, sizeof profile_format - 2))
        return 0;
    const char *cursor = text + sizeof profile_format - 2;
    if (*cursor == '\r')
        ++cursor;
    if (*cursor++ != '\n')
        return 0;
    int bindings[NOVA_ACTION_COUNT], alternatives[NOVA_ACTION_COUNT] = {0}, values[PROFILE_SETTINGS];
    for (int action = 0; action < NOVA_ACTION_COUNT; ++action)
        if (!read_number(&cursor, actions[action].setting, 0, SDL_SCANCODE_COUNT - 1, &bindings[action]))
            return 0;
    if (!old) {
        for (int action = 0; action < NOVA_ACTION_COUNT; ++action) {
            char name[48];
            if (!read_number(&cursor, binding_setting(action, true, name), 0, SDL_SCANCODE_COUNT - 1, &alternatives[action]))
                return 0;
        }
    }
    for (int i = 0; i < PROFILE_SETTINGS; ++i)
        if (!read_number(&cursor, profile_settings[i].key, profile_settings[i].minimum, profile_settings[i].maximum, &values[i]))
            return 0;
    const int page = values[0];
    if (*cursor || reserved((SDL_Scancode)page, 0) || page == SDL_SCANCODE_ESCAPE || page == SDL_SCANCODE_TAB ||
        (page >= SDL_SCANCODE_LCTRL && page <= SDL_SCANCODE_RGUI) ||
        !*SDL_GetScancodeName((SDL_Scancode)page))
        return 0;
    bool used[SDL_SCANCODE_COUNT] = {false};
    for (int action = 0; action < NOVA_ACTION_COUNT; ++action) {
        const int pair[2] = {bindings[action], alternatives[action]};
        for (int i = 0; i < 2; ++i) {
            const int key = pair[i];
            if (!key)
                continue;
            if (used[key] || !assignable(action, key, page))
                return 0;
            used[key] = true;
        }
    }
    apply_profile(bindings, alternatives, values);
    return 1;
}

static bool enabled(void)
{
    if (!nova_world_enabled())
        return false;
    char mode[8];
    return strcmp(settings_str("input_mode", "auto", mode, sizeof mode), "pad") != 0;
}

static void publish(void)
{
    unsigned held = keyboard_actions | mouse_actions;
    if (hud_action >= 0)
        held |= 1u << hud_action;
    const unsigned front = 3u << NOVA_WEAPON_1;
    const unsigned back = 3u << NOVA_WEAPON_3;
    const unsigned weapons = held & (front | back);
    const bool native = nova_player_weapons(weapons);
    atomic_store_explicit(&native_weapons, native, memory_order_release);
    if (!weapons)
        weapon_side = -1;
    if (!native && weapon_side == 0)
        held &= ~back;
    if (!native && weapon_side == 1)
        held &= ~front;
    if (menu_back)
        held &= ~(1u << NOVA_MENU);
    atomic_store_explicit(&menu_cancel, menu_back, memory_order_release);
    atomic_store_explicit(&held_actions, held, memory_order_release);
    static unsigned printed = ~0u;
    if (held != printed && getenv("NOVA_PC_PLAYER_TRACE")) {
        // One line per change of the actions the profile holds (bit = enum NovaAction).
        printed = held;
        fprintf(stderr, "nova-actions frame=%llu held=%06x back=%d\n", (unsigned long long)display_frames(), held, menu_back);
    }
}

void nova_actions_reset(void)
{
    keyboard_actions = mouse_actions = 0;
    mouse_owner = 0;
    hud_action = -1;
    weapon_side = -1;
    menu_back = false;
    atomic_store_explicit(&menu_cancel, false, memory_order_release);
    confirm_key = SDL_SCANCODE_UNKNOWN;
    atomic_store_explicit(&menu_confirm, false, memory_order_release);
    atomic_store_explicit(&movie_click, false, memory_order_release);
    memset(owner, 0, sizeof owner);
    memset(active_key, 0, sizeof active_key);
    memset(key_count, 0, sizeof key_count);
    memset(menu_key_state, 0, sizeof menu_key_state);
    atomic_store_explicit(&menu_buttons, 0, memory_order_release);
    atomic_store_explicit(&held_actions, 0, memory_order_release);
    nova_player_invalidate();
}

int nova_actions_busy(void)
{
    const unsigned actions_without_movement = (1u << NOVA_MOVE_FORWARD) - 1u;
    return (atomic_load_explicit(&held_actions, memory_order_acquire) & actions_without_movement) != 0;
}

void nova_actions_context(void)
{
    const bool world = enabled() && nova_world_active() &&
                       !overlay_game_paused() && !overlay_dialog_active();
    if (previous_world != world) {
        // Retain ownership of the physical release after a screen change.
        // The old action stops contributing to the new screen immediately.
        keyboard_actions = mouse_actions = 0;
        memset(active_key, 0, sizeof active_key);
        memset(key_count, 0, sizeof key_count);
        hud_action = -1;
        weapon_side = -1;
        menu_back = false;
        atomic_store_explicit(&menu_cancel, false, memory_order_release);
        // A held Enter keeps its release, so it cannot reach the world as Start, but stops confirming.
        atomic_store_explicit(&menu_confirm, false, memory_order_release);
        atomic_store_explicit(&held_actions, 0, memory_order_release);
        // A menu key held across the change keeps its release but stops pressing its button.
        for (int key = 0; key < SDL_SCANCODE_COUNT; ++key)
            if (menu_key_state[key] == MENU_KEY_HELD)
                menu_key_state[key] = MENU_KEY_SPENT;
        atomic_store_explicit(&menu_buttons, 0, memory_order_release);
        if (!world)
            nova_player_invalidate();
        previous_world = world;
    }
}

static void begin_action(int action)
{
    if (action <= NOVA_WEAPON_4 && weapon_side < 0)
        weapon_side = action >= NOVA_WEAPON_3;
    if (action == NOVA_ACCESS)
        atomic_store_explicit(&interaction_frame, display_frames(), memory_order_release);
    if (action == NOVA_DODGE)
        nova_player_dodge();
}

int nova_action_hud_weapon(int action, int down)
{
    static bool owns_press;
    if (!down) {
        if (!owns_press)
            return 0;
        owns_press = false;
        hud_action = -1;
        publish();
        return 1;
    }
    if (action < NOVA_WEAPON_1 || action > NOVA_WEAPON_4 || !enabled())
        return 0;
    owns_press = true;
    if (nova_world_weapon_actions() & (1u << action)) {
        begin_action(action);
        hud_action = action;
        publish();
    }
    return 1;
}

// Recomp's own keys for the pad buttons (window.c kb_binds, rebindable in F10 > Controls).
static bool stock_button_key(SDL_Keycode key)
{
    static const struct { const char *setting, *initial; } binds[] = {
        {"bind_cross", "Space"}, {"bind_circle", "C"}, {"bind_square", "F"}, {"bind_triangle", "E"},
        {"bind_l", "Q"}, {"bind_r", "R"}, {"bind_start", "Return"}, {"bind_select", "Tab"},
    };
    for (size_t i = 0; i < sizeof binds / sizeof *binds; ++i) {
        char name[32];
        if (SDL_GetKeyFromName(settings_str(binds[i].setting, binds[i].initial, name, sizeof name)) == key)
            return true;
    }
    return false;
}

void nova_latin_key(SDL_Event *event)
{
    if ((event->type != SDL_EVENT_KEY_DOWN && event->type != SDL_EVENT_KEY_UP) || !enabled())
        return;
    const SDL_Scancode scancode = event->key.scancode;
    const SDL_Keycode key = event->key.key;
    if (key < 0x80 || (key & SDLK_SCANCODE_MASK))
        return;
    if (!((scancode >= SDL_SCANCODE_A && scancode <= SDL_SCANCODE_0) ||
          (scancode >= SDL_SCANCODE_MINUS && scancode <= SDL_SCANCODE_SLASH && scancode != SDL_SCANCODE_NONUSHASH)))
        return;
    // SDL's scancode names are the US layout's characters ("R", "1", "[").
    const char *name = SDL_GetScancodeName(scancode);
    if (name && name[0] && !name[1])
        event->key.key = (SDL_Keycode)(name[0] >= 'A' && name[0] <= 'Z' ? name[0] - 'A' + 'a' : name[0]);
}

int nova_menu_key(uint32_t button)
{
    for (size_t i = 0; i < sizeof menu_keys / sizeof *menu_keys; ++i)
        if (menu_keys[i].button == button)
            return menu_keys[i].key;
    return SDL_SCANCODE_UNKNOWN;
}

static void publish_menu_buttons(void)
{
    uint32_t bits = 0;
    for (size_t i = 0; i < sizeof menu_keys / sizeof *menu_keys; ++i)
        if (menu_key_state[menu_keys[i].key] == MENU_KEY_HELD)
            bits |= menu_keys[i].button;
    atomic_store_explicit(&menu_buttons, bits, memory_order_release);
    if (getenv("NOVA_PC_MENU_TEST") || getenv("NOVA_PC_PLAYER_TRACE"))
        fprintf(stderr, "nova-menu-keys frame=%llu buttons=%04x\n", (unsigned long long)display_frames(), (unsigned)bits);
}

// A fresh key press outside the world: a key of the menu scheme presses its button; the arrows,
// Space, C and Recomp's other pad keys are taken and press nothing. Returns 1 when taken.
static int menu_key_down(SDL_Scancode key, SDL_Keycode character)
{
    for (size_t i = 0; i < sizeof menu_keys / sizeof *menu_keys; ++i) {
        if (menu_keys[i].key != key)
            continue;
        menu_key_state[key] = MENU_KEY_HELD;
        publish_menu_buttons();
        return 1;
    }
    switch (key) {
    case SDL_SCANCODE_UP:
    case SDL_SCANCODE_DOWN:
    case SDL_SCANCODE_LEFT:
    case SDL_SCANCODE_RIGHT:
    case SDL_SCANCODE_SPACE:
    case SDL_SCANCODE_C:
        return 1;
    default:
        return stock_button_key(character);
    }
}

int nova_actions_event(const SDL_Event *event, int relative_mouse)
{
    if (event->type == SDL_EVENT_WINDOW_FOCUS_LOST || event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        nova_actions_reset();
        return 0;
    }
    if (!enabled())
        return 0;
    nova_actions_context();
    if (overlay_game_paused() || overlay_dialog_active())
        return 0;

    if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN || event->type == SDL_EVENT_MOUSE_BUTTON_UP) {
        const int button = event->button.button;
        const int action = button == SDL_BUTTON_LEFT ? NOVA_WEAPON_1 :
                           button == SDL_BUTTON_RIGHT ? NOVA_WEAPON_2 :
                           button == SDL_BUTTON_MIDDLE ? NOVA_LOCK : -1;
        if (action < 0 || event->button.which == SDL_TOUCH_MOUSEID)
            return 0;
        const unsigned bit = 1u << action;
        if (event->type == SDL_EVENT_MOUSE_BUTTON_UP && (mouse_owner & bit)) {
            mouse_owner &= ~bit;
            mouse_actions &= ~bit;
            publish();
            return 1;
        }
        if (button == SDL_BUTTON_LEFT && !previous_world)
            atomic_store_explicit(&movie_click, event->type == SDL_EVENT_MOUSE_BUTTON_DOWN, memory_order_release);
        if (!previous_world || !relative_mouse)
            return 0;
        if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            mouse_owner |= bit;
            begin_action(action);
            mouse_actions |= bit;
        }
        publish();
        return 1;
    }
    if (event->type != SDL_EVENT_KEY_DOWN && event->type != SDL_EVENT_KEY_UP)
        return 0;
    const int key = event->key.scancode;
    if (key <= SDL_SCANCODE_UNKNOWN || key >= SDL_SCANCODE_COUNT)
        return 0;
    // Outside the world, an Enter no screen adapter took is Nova's confirm (○), as Esc is ✕.
    const bool enter = key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_KP_ENTER;
    if (enter && confirm_key == key) {
        if (event->type == SDL_EVENT_KEY_UP) {
            confirm_key = SDL_SCANCODE_UNKNOWN;
            atomic_store_explicit(&menu_confirm, false, memory_order_release);
        }
        return 1;
    }
    if (enter && !previous_world && !owner[key] && event->type == SDL_EVENT_KEY_DOWN && !event->key.repeat &&
        !(event->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) && confirm_key == SDL_SCANCODE_UNKNOWN) {
        confirm_key = (SDL_Scancode)key;
        atomic_store_explicit(&menu_confirm, true, memory_order_release);
        return 1;
    }
    if (menu_key_state[key]) {
        if (event->type == SDL_EVENT_KEY_UP) {
            const bool held = menu_key_state[key] == MENU_KEY_HELD;
            menu_key_state[key] = MENU_KEY_FREE;
            if (held)
                publish_menu_buttons();
        }
        return 1;
    }
    if (owner[key]) {
        if (event->type == SDL_EVENT_KEY_UP) {
            const int action = owner[key] - 1;
            if (active_key[key] && --key_count[action] == 0) {
                keyboard_actions &= ~(1u << action);
                if (action == NOVA_MENU)
                    menu_back = false;
            }
            owner[key] = 0;
            active_key[key] = false;
            publish();
        }
        return 1;
    }
    if (event->type != SDL_EVENT_KEY_DOWN || event->key.repeat || nova_blocking_modifiers(key, event->key.mod))
        return 0;
    for (int action = 0; action < NOVA_VIEW; ++action) {
        if (!nova_action_matches(action, key) || (!previous_world && action != NOVA_MENU))
            continue;
        owner[key] = (SDL_Scancode)(action + 1);
        active_key[key] = true;
        if (action == NOVA_MENU)
            menu_back = !previous_world;
        if (key_count[action]++ == 0)
            begin_action(action);
        keyboard_actions |= 1u << action;
        publish();
        return 1;
    }
    if (!previous_world)
        return menu_key_down((SDL_Scancode)key, event->key.key);
    // In the world the profile owns the keys of Recomp's pad bindings: an unused one (Enter, Tab,
    // C since the view moved to Left Ctrl) must not press Start, Select or a face button.
    return previous_world && (key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_KP_ENTER || key == SDL_SCANCODE_TAB ||
                              stock_button_key(event->key.key));
}

uint32_t nova_menu_confirm_button(void)
{
    char value[8];
    return strcmp(settings_str("confirm_button", "circle", value, sizeof value), "cross") ? PAD_CIRCLE : PAD_CROSS;
}

uint32_t nova_menu_back_button(void)
{
    return nova_menu_confirm_button() == PAD_CIRCLE ? PAD_CROSS : PAD_CIRCLE;
}

int nova_blocking_modifiers(int scancode, int modifiers)
{
    int own = 0;
    switch (scancode) {
    case SDL_SCANCODE_LALT: own = SDL_KMOD_LALT; break;
    case SDL_SCANCODE_RALT: own = SDL_KMOD_RALT; break;
    case SDL_SCANCODE_LGUI: own = SDL_KMOD_LGUI; break;
    case SDL_SCANCODE_RGUI: own = SDL_KMOD_RGUI; break;
    default: break;
    }
    return modifiers & ~own & (SDL_KMOD_ALT | SDL_KMOD_GUI);
}

void nova_actions_pad(uint32_t *buttons, uint8_t axes[4], int pstv)
{
    // Transitional input for actions that still use Vita's pad consumer.
    // The independent controller supplies its own bits through the stock path.
    nova_camera_pad(axes);
    nova_menu_axes(axes);
    // The menu scheme lets go when the world comes back, not at the next key event: a W held from the
    // Bridge into the field was D-pad up there for a few frames and opened the weapon palette.
    if (!(enabled() && nova_world_active() && !overlay_game_paused() && !overlay_dialog_active())) {
        if (atomic_load_explicit(&menu_confirm, memory_order_acquire))
            *buttons |= nova_menu_confirm_button();
        if (atomic_load_explicit(&menu_cancel, memory_order_acquire))
            *buttons |= nova_menu_back_button();
        // Nova skips its movies and its event scenes (the cut scenes and conversations under a story box)
        // with SELECT alone. Esc (and the right button, which is Esc in the menus) skips both; in a movie,
        // where nothing else listens, Enter and the left button do too. In a scene they advance the line.
        const bool cancel = atomic_load_explicit(&menu_cancel, memory_order_acquire);
        if ((movie_playing() && (cancel || atomic_load_explicit(&menu_confirm, memory_order_acquire) ||
                                 atomic_load_explicit(&movie_click, memory_order_acquire))) ||
            (cancel && nova_menu_scene()))
            *buttons |= PAD_SELECT;
        uint32_t menu = atomic_load_explicit(&menu_buttons, memory_order_acquire);
        if (pstv && (menu & (PAD_L | PAD_R)))
            menu = (menu & ~(uint32_t)(PAD_L | PAD_R)) | (menu & PAD_L ? PAD_L1 : 0) | (menu & PAD_R ? PAD_R1 : 0);
        *buttons |= menu;
    }
    const unsigned held = atomic_load_explicit(&held_actions, memory_order_acquire);
    if (!held)
        return;
    const unsigned movement = held >> NOVA_MOVE_FORWARD;
    if (movement) {
        const int x = !!(movement & 8u) - !!(movement & 2u);
        const int y = !!(movement & 4u) - !!(movement & 1u);
        const int tilt = x && y ? 90 : 127;
        axes[0] = (uint8_t)(128 + x * tilt);
        axes[1] = (uint8_t)(128 + y * tilt);
    }
    if (!atomic_load_explicit(&native_weapons, memory_order_acquire)) {
        if (held & ((1u << NOVA_WEAPON_3) | (1u << NOVA_WEAPON_4)))
            *buttons |= pstv ? PAD_R1 : PAD_R;
        if (held & ((1u << NOVA_WEAPON_1) | (1u << NOVA_WEAPON_3)))
            *buttons |= PAD_SQUARE;
        if (held & ((1u << NOVA_WEAPON_2) | (1u << NOVA_WEAPON_4)))
            *buttons |= PAD_TRIANGLE;
    }
    if (held & (1u << NOVA_JUMP))
        *buttons |= PAD_CROSS;
    if (held & (1u << NOVA_LOCK))
        *buttons |= pstv ? PAD_L1 : PAD_L;
    if (held & (1u << NOVA_AUTORUN))
        *buttons |= PAD_SELECT;
    if (held & (1u << NOVA_MENU))
        *buttons |= PAD_START;

    if (held & (1u << NOVA_ACCESS)) {
        const uint64_t frame = atomic_load_explicit(&interaction_frame, memory_order_acquire);
        if (display_frames() - frame <= 1) {
            axes[0] = axes[1] = 128;
            *buttons |= PAD_CIRCLE;
        }
    }
}
