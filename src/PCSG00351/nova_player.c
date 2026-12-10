#include "nova_player.h"

#include "nova_world.h"
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint64_t display_frames(void);

static pthread_mutex_t player_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint32_t controller;
    uint64_t seen;
    uint64_t dodge_frame;
    bool dodge_pending;
    unsigned weapon_keys;
    unsigned weapon_pressed;
    int weapon[2];
    uint64_t weapon_frame[4];
} player = {.weapon = {-1, -1}};
static _Thread_local int attack_side[2] = {-1, -1};
static _Thread_local int palette_side = -1;

int nova_player_dodge(void)
{
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&player_lock);
    const bool ready = player.controller && frame - player.seen <= 2;
    if (ready) {
        player.dodge_pending = true;
        player.dodge_frame = frame;
    }
    pthread_mutex_unlock(&player_lock);
    return ready;
}

int nova_player_weapons(unsigned mask)
{
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&player_lock);
    const bool ready = player.controller && frame - player.seen <= 2;
    const unsigned pressed = ready ? mask & ~player.weapon_keys : 0;
    for (int slot = 0; slot < 4; ++slot)
        if (pressed & (1u << slot))
            player.weapon_frame[slot] = frame;
    player.weapon_pressed |= pressed;
    player.weapon_keys = ready ? mask : 0;
    pthread_mutex_unlock(&player_lock);
    return ready;
}

static void cancel_weapons(void)
{
    player.weapon[0] = player.weapon[1] = -1;
    player.weapon_keys = player.weapon_pressed = 0;
}

void nova_player_invalidate(void)
{
    pthread_mutex_lock(&player_lock);
    player.controller = 0;
    player.dodge_pending = false;
    cancel_weapons();
    pthread_mutex_unlock(&player_lock);
}

static void receive_input(Cpu *cpu, unsigned action, unsigned phase)
{
    const GuestFn receive = recomp_lookup(0x818939e2u);
    if (!receive || cpu->stop)
        return;
    const uint32_t input = (cpu->r[13] - 24u) & ~7u;
    memset(G(input), 0, 24);
    WR32(input + 0x10u, action);
    WR32(input + 0x14u, phase);
    Cpu call = *cpu;
    call.r[13] = input;
    call.r[1] = input;
    receive(&call);
    if (call.stop)
        cpu->stop = call.stop;
}

void nova_player_tick(Cpu *cpu)
{
    attack_side[0] = attack_side[1] = palette_side = -1;
    const uint32_t controller = cpu->r[0];
    if (!controller || RD32(controller) != 0x82417894u || !nova_world_enabled())
        return;
    const uint32_t input_layer = RD32(controller + 0x44u);
    if (!input_layer || !RD8(input_layer + 0x2du))
        return;
    const uint64_t frame = display_frames();
    const bool active = nova_world_active();
    unsigned phase[2] = {0, 0};

    pthread_mutex_lock(&player_lock);
    const bool same_controller = player.controller == controller;
    const bool dodge = active && player.dodge_pending && same_controller &&
                       frame - player.dodge_frame <= 3;
    player.controller = controller;
    player.seen = frame;
    player.dodge_pending = false;
    if (!active || !same_controller) {
        cancel_weapons();
    } else {
        // The original actor has one press/hold/release channel per attack
        // button. Keep its chosen side until release, including for a charge.
        for (unsigned channel = 0; channel < 2; ++channel) {
            int slot = player.weapon[channel];
            if (slot >= 0) {
                phase[channel] = player.weapon_keys & (1u << slot) ? 2u : 4u;
                if (phase[channel] == 4)
                    player.weapon[channel] = -1;
                player.weapon_pressed &= ~(5u << channel);
            } else {
                const unsigned pressed = player.weapon_pressed & (5u << channel);
                if (!pressed)
                    continue;
                slot = pressed & (1u << channel) ? (int)channel : (int)channel + 2;
                if (pressed == (5u << channel) && player.weapon_frame[channel + 2] < player.weapon_frame[channel])
                    slot = (int)channel + 2;
                player.weapon_pressed &= ~(5u << channel);
                if (frame - player.weapon_frame[slot] <= 3) {
                    player.weapon[channel] = slot;
                    phase[channel] = 1;
                }
            }
            if (phase[channel])
                attack_side[channel] = slot >= 2;
        }
    }
    pthread_mutex_unlock(&player_lock);

    for (unsigned channel = 0; channel < 2; ++channel)
        if (phase[channel])
            receive_input(cpu, 3u + channel, phase[channel]);
    if (dodge)
        receive_input(cpu, 6, 1);
}

void nova_player_trace_sample(Cpu *cpu)
{
    if (!getenv("NOVA_PC_PLAYER_TRACE"))
        return;
    const uint32_t sample = cpu->r[1];
    const uint32_t action = RD32(sample + 0x10u), phase = RD32(sample + 0x14u);
    if (action >= 3 && action <= 17 && phase != 2)
        fprintf(stderr, "nova-player sample frame=%" PRIu64 " action=%u phase=%u\n",
                display_frames(), action, phase);
}

void nova_player_attack_side(Cpu *cpu)
{
    const uint32_t channel = RD32(cpu->r[11] + 0x5a0u);
    palette_side = channel < 2 ? attack_side[channel] : -1;
    if (palette_side >= 0 && getenv("NOVA_PC_PLAYER_TRACE"))
        fprintf(stderr, "nova-player weapon frame=%" PRIu64 " slot=%u\n",
                display_frames(), 1u + channel + 2u * (unsigned)palette_side);
}

void nova_player_palette_side(Cpu *cpu, unsigned reg)
{
    if (palette_side >= 0)
        cpu->r[reg] = (uint32_t)palette_side;
}

void nova_player_clear_attack_side(void)
{
    palette_side = -1;
}

void nova_player_dodge_check(Cpu *cpu)
{
    if ((cpu->r[1] & 0x400u) && getenv("NOVA_PC_PLAYER_TRACE"))
        fprintf(stderr, "nova-player dodge admitted frame=%" PRIu64 " blocked=%u\n",
                display_frames(), (unsigned)RD8(cpu->r[11] + 0x7c8u));
}
