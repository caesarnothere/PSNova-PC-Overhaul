#ifndef NOVA_WORLD_H
#define NOVA_WORLD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Cpu Cpu;
typedef union SDL_Event SDL_Event;

typedef struct NovaWheel {
    unsigned occupied;
    unsigned weapon_type[6];
    uint32_t weapon_name[6];
    int equipped;
    int selected;
    float x;
    float y;
} NovaWheel;

int nova_world_enabled(void);
int nova_world_active(void);
int nova_world_event(const SDL_Event *event);
int nova_world_wheel(NovaWheel *snapshot);
unsigned nova_world_weapon_icons(uint32_t icons[4]);
void nova_world_cancel(void);
void nova_world_tick(Cpu *cpu);
void nova_world_begin_equip(Cpu *cpu);
void nova_world_confirm_equip(Cpu *cpu);
void nova_world_equip_index(Cpu *cpu);
void nova_world_pause_boundary(Cpu *cpu);
void nova_world_network_boundary(Cpu *cpu);
void nova_world_radar(Cpu *cpu);

#ifdef __cplusplus
}
#endif

#endif
