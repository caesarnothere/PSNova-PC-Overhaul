#ifndef NOVA_SUBPAGE_H
#define NOVA_SUBPAGE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Cpu Cpu;
typedef struct NovaSubpalette {
    unsigned occupied;
    int32_t count[10];
    uint32_t icon[10];
    int scancode;
    // What the stock sub palette HUD (8193d0c8) shows per cell, read from the same fields:
    int32_t timer[10];  // the number the stock HUD shows over a kind 4 cell (cell +0x14), or -1
    int32_t gauge[10];  // the stock "skill_Gage" value of kind 5/7 cells (+0x0c/+0x10) as 0..100, or -1
    int held;           // 1..10 while a PC key or click holds that cell, else 0
} NovaSubpalette;

void nova_subpage_invalidate(void);
int nova_subpage_keyboard(int scancode, int down, int repeat);
int nova_subpalette_enabled(void);
int nova_subpage_binding(void);
int nova_subpage_bind(int scancode);
int nova_subpage_snapshot(int *scancode);
int nova_subpalette_status(NovaSubpalette *status);
uint32_t nova_icon_from_string(uint32_t object);
int nova_subpage_click(void);
int nova_subslot_click(int position, int down);
int nova_subslot_busy(void);
void nova_test_keyboard_window(uint32_t window);
void nova_subpage_gate(Cpu *cpu);
void nova_subpage_action(Cpu *cpu);
void nova_subpage_commit(Cpu *cpu);
int nova_subslot_keyboard(int scancode, int down, int repeat, int modifiers);
int nova_subslot_action(Cpu *cpu);
void nova_subslot_cancel_tick(Cpu *cpu);
void nova_subslot_native(Cpu *cpu, int release);
void nova_subslot_cancel_native(Cpu *cpu);
void nova_subslot_trace(Cpu *cpu);

#ifdef __cplusplus
}
#endif

#endif
