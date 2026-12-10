#ifndef NOVA_PLAYER_H
#define NOVA_PLAYER_H

#include "rt.h"

int nova_player_dodge(void);
int nova_player_weapons(unsigned mask);
void nova_player_invalidate(void);
void nova_player_tick(Cpu *cpu);
void nova_player_dodge_check(Cpu *cpu);
void nova_player_trace_sample(Cpu *cpu);
void nova_player_attack_side(Cpu *cpu);
void nova_player_palette_side(Cpu *cpu, unsigned reg);
void nova_player_clear_attack_side(void);

#endif
