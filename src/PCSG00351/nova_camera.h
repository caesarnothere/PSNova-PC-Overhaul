#ifndef NOVA_CAMERA_H
#define NOVA_CAMERA_H

#include "rt.h"
typedef union SDL_Event SDL_Event;
void nova_camera_normal_enter(Cpu *cpu);
void nova_camera_normal_delta(Cpu *cpu);
void nova_camera_normal_center(Cpu *cpu);
void nova_camera_tps_enter(Cpu *cpu);
void nova_camera_tps_delta(Cpu *cpu);
void nova_camera_tps_center(Cpu *cpu);
void nova_camera_lock_tick(Cpu *cpu);
int nova_camera_world_event(const SDL_Event *event);
void nova_camera_pad(uint8_t axes[4]);
int nova_camera_target_locked(void);
void nova_camera_input_boundary(void);
int nova_camera_enabled(void);
int nova_camera_switch_keyboard(int scancode, int down, int repeat, int modifiers);
void nova_camera_switch_action(Cpu *cpu);
void nova_camera_switch_dispatch(Cpu *cpu);

#endif
