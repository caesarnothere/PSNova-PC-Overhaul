#ifndef NOVA_ACTIONS_H
#define NOVA_ACTIONS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef union SDL_Event SDL_Event;

enum NovaAction {
    NOVA_WEAPON_1, NOVA_WEAPON_2, NOVA_WEAPON_3, NOVA_WEAPON_4,
    NOVA_JUMP, NOVA_DODGE, NOVA_ACCESS, NOVA_AUTORUN, NOVA_LOCK, NOVA_MENU,
    NOVA_MOVE_FORWARD, NOVA_MOVE_LEFT, NOVA_MOVE_BACK, NOVA_MOVE_RIGHT,
    NOVA_VIEW, NOVA_CENTER, NOVA_MAP, NOVA_WHEEL,
    NOVA_INVENTORY, NOVA_EQUIPMENT, NOVA_JOURNAL, NOVA_STATUS,
    NOVA_ACTION_COUNT
};

int nova_actions_event(const SDL_Event *event, int relative_mouse);
/* Recomp's own key bindings (Space, C, F, E, Q, R) match the layout's character. Under a non-Latin
 * layout (where R types another letter) a letter, digit or punctuation key gets its US character back. */
void nova_latin_key(SDL_Event *event);
void nova_actions_context(void);
void nova_actions_reset(void);
int nova_actions_busy(void);
unsigned nova_world_weapon_actions(void);
int nova_camera_target_locked(void);
int nova_action_hud_weapon(int action, int down);
void nova_actions_pad(uint32_t *buttons, uint8_t axes[4], int pstv);
const char *nova_action_label(int action);
const char *nova_action_key(int action);
const char *nova_alternate_key(int action);
const char *nova_keycap(int scancode);
int nova_action_binding(int action);
int nova_action_matches(int action, int scancode);
int nova_action_keyboard_used(int scancode);
int nova_action_bind(int action, int alternate, int scancode);
int nova_action_swap(int first, int first_alternate, int second, int second_alternate);
void nova_profile_reset(void);
int nova_profile_export(const char *path);
int nova_profile_import(const char *path);
/* The game's menu confirm and back pad buttons: Circle and Cross, traded when Recomp's
 * F10 > Controls > Confirm button is Cross (settings "confirm_button", Beta 3). Gameplay keeps its buttons. */
uint32_t nova_menu_confirm_button(void);
uint32_t nova_menu_back_button(void);
/* The menus' key (scancode) for a pad button in the menu scheme: W/A/S/D the D-pad, Q/E L/R,
 * R Triangle, F Square, Tab SELECT. SDL_SCANCODE_UNKNOWN (0) for a button the scheme has no key for. */
int nova_menu_key(uint32_t button);
/* Modifiers that keep a key from acting in the world: Alt (the free cursor) and the system key.
 * Ctrl is a game key (Left Ctrl switches the view), and a modifier key never blocks itself. */
int nova_blocking_modifiers(int scancode, int modifiers);

#ifdef __cplusplus
}
#endif

#endif
