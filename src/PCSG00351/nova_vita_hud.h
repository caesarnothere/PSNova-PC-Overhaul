#ifndef NOVA_VITA_HUD_H
#define NOVA_VITA_HUD_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Cpu Cpu;

void nova_vita_hud_create(Cpu *cpu);
void nova_vita_hud_destroyed(Cpu *cpu);
void nova_vita_hud_visible(Cpu *cpu);
void nova_vita_hud_sync(Cpu *cpu);

#ifdef __cplusplus
}
#endif

#endif
