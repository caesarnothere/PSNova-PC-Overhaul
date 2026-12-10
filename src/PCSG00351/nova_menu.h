#ifndef NOVA_MENU_H
#define NOVA_MENU_H

#include "rt.h"

typedef union SDL_Event SDL_Event;

#define NOVA_TEST_CAPTURE_MOUSE 0xfffffffeu
#define NOVA_TEST_PROBE_MOUSE 0xfffffffdu

int nova_menu_owns_input(void);
// An event scene over a closed world that no window adapter has (a conversation, a cut scene with or
// without a box): Esc skips it with SELECT.
int nova_menu_scene(void);
int nova_tutorial_focus(void);
int nova_result_ready(void);
// The live zone of a help window control (1 close, 2 previous page, 3 next page) on Nova's 960 x 544
// canvas, while a help window is on show and its layout has that control.
int nova_tutorial_rect(int action, float rect[4]);
// Where the PC HUD last drew one of its own controls, in window points.
enum { NOVA_HUD_RESULT, NOVA_HUD_HELP_CLOSE, NOVA_HUD_CONTROLS };
void nova_menu_hud_control(int control, float left, float top, float right, float bottom);
// Equip Gran Arts: where the Vita's buttons for the weapon actions stand on the attack palette screens,
// in Nova's 960 x 544 canvas: left, top, right, bottom and the action (NOVA_WEAPON_1..4, or -1 for the R
// legend between the two sets). Returns how many were stored.
int nova_menu_palette_keys(float (*keys)[5], int limit);
int nova_menu_event(const SDL_Event *event, int x, int y);
// True once for a left press that nova_menu_event left to the game's own touch: no adapter took it and
// it landed on a shown part of a screen that takes input now (see scene_touch_targets).
int nova_menu_touch_pass(const SDL_Event *event);
void nova_menu_pad(uint32_t *buttons);
// The right stick from a left-button drag on a model view (the character editor, the Makeover Shop).
void nova_menu_axes(uint8_t axes[4]);
void nova_menu_cancel(void);
void nova_tutorial_ready(Cpu *cpu);
void nova_tutorial_action(Cpu *cpu, unsigned action);
void nova_dialogue_tick(Cpu *cpu);
void nova_dialogue_advance(Cpu *cpu);
// An event script runner's key wait (0x8180d696, r0 the runner), once a frame.
void nova_event_key(Cpu *cpu);
void nova_result_advance(Cpu *cpu);
void nova_title_tick(Cpu *cpu);
void nova_menu_tick(Cpu *cpu);
// The command help bar (button hints, 0x8194b36e r0) as it updates.
void nova_command_help(Cpu *cpu);
void nova_menu_initial_selection(Cpu *cpu);
int nova_menu_seek_row(Cpu *cpu);
void nova_menu_row(Cpu *cpu);
int nova_menu_tab(Cpu *cpu);
void nova_menu_confirm(Cpu *cpu);
void nova_test_pointer(uint32_t window, int x, int y, char kind);
void nova_menu_route(Cpu *cpu);
int nova_menu_widget_input(Cpu *cpu);
void nova_list_shown(Cpu *cpu);
void nova_list_tick(Cpu *cpu);
void nova_menu_settings_close(Cpu *cpu);
void nova_prompt_created(uint32_t object);
void nova_prompt_destroyed(uint32_t object);

#endif
