#include "nova_camera.h"
#include "nova_actions.h"
#include "nova_world.h"

#include "overlay.h"
#include "settings.h"
#include <SDL3/SDL.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

extern uint64_t display_frames(void);
extern int window_kbm_active(void);
extern int window_mouse_delta(float *dx, float *dy);
extern float window_mouse_sens(void);
extern int window_mouse_invert(void);
extern int window_raw_look(void);

static _Thread_local uint32_t active_camera;
static atomic_uint input_generation;
static pthread_mutex_t switch_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint32_t camera_button;
    uint64_t ready_frame;
    SDL_Scancode owned;
    bool pending;
} camera_switch;
static struct {
    uint64_t center_frame;
    uint64_t lock_frame;
    uint64_t wheel_frame;
    uint64_t lock_since;  // first frame of the current lock
    int target_steps;
    int pulse;
    bool locked;
    bool center_pending;
    SDL_Scancode center_owned;
} camera_world;

int nova_camera_enabled(void)
{
    const char *value = getenv("NOVA_PC_NORMAL_CAMERA");
    return value ? value[0] == '1' : nova_world_enabled() || settings_int("nova_normal_camera", 0) != 0;
}

void nova_camera_input_boundary(void)
{
    atomic_fetch_add_explicit(&input_generation, 1, memory_order_release);
    pthread_mutex_lock(&switch_lock);
    camera_switch.camera_button = 0;
    camera_switch.pending = false;
    camera_switch.owned = SDL_SCANCODE_UNKNOWN;
    camera_world.center_pending = false;
    camera_world.center_owned = SDL_SCANCODE_UNKNOWN;
    camera_world.target_steps = camera_world.pulse = 0;
    camera_world.locked = false;
    pthread_mutex_unlock(&switch_lock);
}

static void camera_enter(Cpu *cpu, uint32_t caller, uint32_t vtable)
{
    uint32_t camera = cpu->r[0];
    active_camera = cpu->r[14] == caller && camera && RD32(camera) == vtable ? camera : 0;
}

static float camera_gain(const char *setting)
{
    const int percent = settings_int(setting, 100);
    return 0.01f * fminf(400.0f, fmaxf(25.0f, (float)percent));
}

static void camera_delta(Cpu *cpu, bool tps)
{
    // Both stock input stages use s0/s1 for angular increments and s9/s10 for yaw/pitch.
    const uint32_t camera = cpu->r[4];
    if (!camera || camera != active_camera)
        return;

    static _Thread_local uint32_t previous_camera;
    static _Thread_local uint64_t previous_frame;
    static _Thread_local unsigned previous_generation;
    static _Thread_local unsigned trace_rows;
    const bool scripted = getenv("NOVA_PC_CAMERA_SCRIPT") != NULL;
    if (!nova_camera_enabled() || overlay_game_paused() || overlay_dialog_active() ||
        (!scripted && (!window_kbm_active() || !window_raw_look()))) {
        previous_camera = 0;
        return;
    }

    const uint64_t frame = display_frames();
    const unsigned generation = atomic_load_explicit(&input_generation, memory_order_acquire);
    float dx = 0.0f, dy = 0.0f;
    if (camera != previous_camera || frame != previous_frame || generation != previous_generation) {
        if (!window_mouse_delta(&dx, &dy)) {
            previous_camera = 0;
            return;
        }
        if (camera != previous_camera || frame - previous_frame > 2 || generation != previous_generation)
            dx = dy = 0.0f;
        previous_camera = camera;
        previous_frame = frame;
        previous_generation = generation;
    }
    if (generation != atomic_load_explicit(&input_generation, memory_order_acquire))
        return;
    // Locked on, the camera follows the target and the stock stage's own increments carry the wheel's
    // target steps (nova_camera_pad). Mouse motion is read and dropped: it turned the lock to another
    // target, and only the wheel switches targets. The host's right-stick stand-in
    // is muted in nova_camera_pad.
    if (nova_camera_target_locked())
        return;
    const float sensitivity = window_mouse_sens();
    if (!isfinite(dx) || !isfinite(dy) || !(sensitivity > 0.0f && sensitivity <= 5.0f))
        return;

    // Radians per SDL relative count. Nova owns the pitch clamp and final position.
    float rate = 0.0013962634f * sensitivity;
    int invert_y = window_mouse_invert();
    if ((dx || dy) && nova_world_enabled()) {
        rate *= camera_gain(tps ? "nova_tps_gain" : "nova_normal_gain");
        dx *= camera_gain("nova_yaw_gain") * (settings_int("nova_invert_x", 0) ? -1.0f : 1.0f);
        dy *= camera_gain("nova_pitch_gain");
        invert_y = settings_int("nova_invert_y", invert_y);
    }
    cpu->vfp.f[0] = dx * rate;
    cpu->vfp.f[1] = -dy * rate * (invert_y ? -1.0f : 1.0f);
    if (scripted && (dx || dy) && trace_rows++ < 240)
        fprintf(stderr, "nova-camera frame=%" PRIu64 " object=%08" PRIx32
                " counts=%.3f,%.3f angle=%.6f,%.6f step=%.6f,%.6f mode=%s\n",
                frame, camera, dx, dy, cpu->vfp.f[9], cpu->vfp.f[10],
                cpu->vfp.f[0], -cpu->vfp.f[1], tps ? "tps" : "normal");
}

void nova_camera_normal_enter(Cpu *cpu) { camera_enter(cpu, 0x81883c15u, 0x82416e58u); }
void nova_camera_normal_delta(Cpu *cpu) { camera_delta(cpu, false); }
void nova_camera_tps_enter(Cpu *cpu) { camera_enter(cpu, 0x816c5925u, 0x8240c7bcu); }
void nova_camera_tps_delta(Cpu *cpu) { camera_delta(cpu, true); }

static bool camera_switch_modal(void)
{
    return overlay_is_open() || overlay_game_paused() || overlay_dialog_active();
}

static bool target_locked(uint64_t frame)
{
    return camera_world.locked && frame - camera_world.lock_frame <= 2;
}

int nova_camera_target_locked(void)
{
    pthread_mutex_lock(&switch_lock);
    const bool locked = target_locked(display_frames());
    pthread_mutex_unlock(&switch_lock);
    return locked;
}

void nova_camera_lock_tick(Cpu *cpu)
{
    const uint32_t camera = cpu->r[0];
    if (!nova_world_enabled() || !camera || RD32(camera) != 0x82416de4u)
        return;
    const uint32_t target = RD32(camera + 0xa0u), part = RD32(camera + 0xa4u);
    pthread_mutex_lock(&switch_lock);
    if ((target | part) != 0 && !target_locked(display_frames()))
        camera_world.lock_since = display_frames();
    camera_world.locked = (target | part) != 0;
    camera_world.lock_frame = display_frames();
    pthread_mutex_unlock(&switch_lock);
    // --player-trace: each change of the locked target (+0xa0/+0xa4; 0 = none).
    static uint32_t previous_target, previous_part;
    if ((target != previous_target || part != previous_part) && getenv("NOVA_PC_PLAYER_TRACE"))
        fprintf(stderr, "nova-camera lock frame=%" PRIu64 " target=%08" PRIx32 " part=%08" PRIx32 "\n",
                display_frames(), target, part);
    previous_target = target;
    previous_part = part;
}

int nova_camera_world_event(const SDL_Event *event)
{
    const bool wheel = event->type == SDL_EVENT_MOUSE_WHEEL;
    const bool down = event->type == SDL_EVENT_KEY_DOWN;
    const bool up = event->type == SDL_EVENT_KEY_UP;
    if (!wheel && (!(down || up) || !nova_action_matches(NOVA_CENTER, event->key.scancode)))
        return 0;
    const bool active = nova_world_enabled() && nova_world_active() && !camera_switch_modal();
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&switch_lock);
    bool consumed = false;
    if (wheel) {
        if (getenv("NOVA_PC_PLAYER_TRACE"))
            fprintf(stderr, "nova-camera wheel frame=%" PRIu64 " y=%.1f active=%d raw=%d locked=%d last=%" PRIu64 "\n",
                    frame, event->wheel.y, active, window_raw_look(), camera_world.locked, camera_world.lock_frame);
        // Mouse aim Direct or Stick (Recomp's F8, beside the F1-F5 subpalette keys, so easily switched):
        // locked on, the mouse never drives
        // the stick (nova_camera_pad), so the wheel's steps are the same in both.
        if (active && target_locked(frame)) {
            const int direction = event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1;
            const float amount = event->wheel.y * direction;
            if (isfinite(amount) && amount != 0.0f) {
                const int count = (int)fmaxf(-6.0f, fminf(6.0f, amount));
                int steps = camera_world.target_steps + (count ? count : (amount > 0.0f ? 1 : -1));
                camera_world.target_steps = steps < -6 ? -6 : steps > 6 ? 6 : steps;
                consumed = true;
            }
        }
    } else {
        if (down && !camera_world.center_owned && !event->key.repeat && active && !target_locked(frame) &&
            !nova_blocking_modifiers(event->key.scancode, event->key.mod)) {
            camera_world.center_frame = frame;
            camera_world.center_pending = true;
            camera_world.center_owned = event->key.scancode;
        }
        consumed = camera_world.center_owned == event->key.scancode;
        if (up && consumed)
            camera_world.center_owned = SDL_SCANCODE_UNKNOWN;
    }
    pthread_mutex_unlock(&switch_lock);
    return consumed;
}

void nova_camera_pad(uint8_t axes[4])
{
    if (!nova_world_enabled())
        return;
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&switch_lock);
    if (!target_locked(frame)) {
        camera_world.target_steps = camera_world.pulse = 0;
    } else if (frame != camera_world.wheel_frame) {
        const int steps = camera_world.target_steps;
        camera_world.wheel_frame = frame;
        camera_world.pulse = camera_world.pulse ? 0 : (steps > 0) - (steps < 0);
        camera_world.target_steps -= camera_world.pulse;
        if (camera_world.pulse && getenv("NOVA_PC_PLAYER_TRACE"))
            fprintf(stderr, "nova-camera target step frame=%" PRIu64 " direction=%d left=%d\n", frame,
                    camera_world.pulse, camera_world.target_steps);
    }
    // Locked on, the camera is the lock camera (0x82416de4) and the raw-look hook above never runs, so
    // after 0.3 s the host turns mouse motion into the right stick, and the right stick turns the lock to
    // the next target on every left or right mouse move. With keyboard
    // and mouse the right stick is the wheel's steps alone; a pad's own stick still switches.
    if (target_locked(frame) && window_kbm_active()) {
        // Logged once a lock: the log shows the mouse reached the stick and was held back.
        static uint64_t logged_lock;
        if ((abs(axes[2] - 128) > 8 || abs(axes[3] - 128) > 8) && logged_lock != camera_world.lock_since &&
            getenv("NOVA_PC_INPUT_LOG")) {
            logged_lock = camera_world.lock_since;
            fprintf(stderr, "nova-camera lock mute frame=%" PRIu64 " stick=%u,%u\n", frame, axes[2], axes[3]);
        }
        axes[2] = axes[3] = 128;
    }
    if (camera_world.pulse)
        axes[2] = camera_world.pulse > 0 ? 255 : 0;
    pthread_mutex_unlock(&switch_lock);
}

static bool consume_center(uint32_t camera, uint32_t vtable)
{
    if (!camera || camera != active_camera || RD32(camera) != vtable || camera_switch_modal())
        return false;
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&switch_lock);
    const bool center = camera_world.center_pending && frame - camera_world.center_frame <= 3;
    camera_world.center_pending = false;
    pthread_mutex_unlock(&switch_lock);
    if (center)
        atomic_fetch_add_explicit(&input_generation, 1, memory_order_release);
    return center;
}

void nova_camera_normal_center(Cpu *cpu)
{
    // R0 contains the player orientation for the native camera-follow calculation.
    const uint32_t camera = cpu->r[4], orientation = cpu->r[0];
    if (!orientation || !consume_center(camera, 0x82416e58u))
        return;
    union { uint32_t bits; float value; } x = {RD32(orientation)}, y = {RD32(orientation + 4u)},
                                         z = {RD32(orientation + 8u)}, w = {RD32(orientation + 12u)};
    const float yaw = atan2f(2.0f * (x.value * z.value + y.value * w.value),
                            1.0f - 2.0f * (x.value * x.value + y.value * y.value));
    if (!isfinite(yaw))
        return;
    const union { float value; uint32_t bits; } angle = {yaw};
    WR32(camera + 0x180u, angle.bits);
    WR32(camera + 0x184u, RD32(camera + 0x2bcu));
    // Any previous interpolated view change ends on the explicit center command.
    WR32(camera + 0x2a8u, 0);
    if (getenv("NOVA_PC_SUBSLOT_KEYS") || getenv("NOVA_PC_PLAYER_TRACE"))
        fprintf(stderr, "nova-camera center frame=%" PRIu64 " mode=normal yaw=%.6f\n", display_frames(), yaw);
}

void nova_camera_tps_center(Cpu *cpu)
{
    // The stock controller already converted the player's forward vector to yaw in S0.
    const uint32_t camera = cpu->r[5];
    if (!consume_center(camera, 0x8240c7bcu) || !isfinite(cpu->vfp.f[0]))
        return;
    const union { float value; uint32_t bits; } angle = {cpu->vfp.f[0]};
    WR32(camera + 0xe0u, angle.bits);
    WR32(camera + 0xe4u, 0);
    if (getenv("NOVA_PC_SUBSLOT_KEYS") || getenv("NOVA_PC_PLAYER_TRACE"))
        fprintf(stderr, "nova-camera center frame=%" PRIu64 " mode=tps yaw=%.6f\n", display_frames(), angle.value);
}

int nova_camera_switch_keyboard(int scancode, int down, int repeat, int modifiers)
{
    if (nova_world_enabled() ? !nova_action_matches(NOVA_VIEW, scancode) : scancode != SDL_SCANCODE_LCTRL)
        return 0;
    const bool available = nova_camera_enabled() && !camera_switch_modal() &&
                           !nova_blocking_modifiers(scancode, modifiers);
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&switch_lock);
    bool owned = camera_switch.owned == scancode;
    if (!down) {
        if (owned)
            camera_switch.owned = SDL_SCANCODE_UNKNOWN;
    } else if (!camera_switch.owned && !repeat && available && camera_switch.camera_button &&
               frame - camera_switch.ready_frame <= 1) {
        camera_switch.owned = (SDL_Scancode)scancode;
        camera_switch.pending = owned = true;
    }
    pthread_mutex_unlock(&switch_lock);
    if (getenv("NOVA_PC_CAMERA_SWITCH_KEYS_FRAME"))
        fprintf(stderr, "nova-camera-switch key frame=%" PRIu64 " down=%d repeat=%d consumed=%d\n",
                frame, down, repeat, owned);
    return owned;
}

static bool camera_switch_queued(const char *script, uint64_t frame)
{
    while (script && *script) {
        char *end;
        const uint64_t selected = strtoull(script, &end, 10);
        if (end == script)
            return false;
        if (selected == frame)
            return true;
        script = *end == ',' ? end + 1 : NULL;
    }
    return false;
}

void nova_camera_switch_action(Cpu *cpu)
{
    const char *script = getenv("NOVA_PC_CAMERA_SWITCH_SCRIPT");
    const bool trace = script || getenv("NOVA_PC_CAMERA_SWITCH_KEYS_FRAME");
    if ((!script && !nova_camera_enabled()) || camera_switch_modal())
        return;
    // The CameraTouch action is already in the active interface. Nova reads its own
    // state and sends Normal or OverShoulder through the stock handler.
    const uint32_t owner = RD32(cpu->r[13] + 0x1d8u);
    const uint32_t button = owner ? RD32(owner + 0x18cu) : 0;
    const uint32_t mode = button ? RD32(button + 0x24u) : UINT32_MAX;
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&switch_lock);
    const bool same = button == camera_switch.camera_button && frame - camera_switch.ready_frame <= 1;
    const bool fresh = !same || frame != camera_switch.ready_frame;
    if (!same)
        camera_switch.pending = false;
    camera_switch.camera_button = mode <= 1 || mode == 3 ? button : 0;
    camera_switch.ready_frame = frame;
    const bool pressed = camera_switch.camera_button && fresh &&
                         (camera_switch.pending || camera_switch_queued(script, frame));
    if (pressed) {
        camera_switch.pending = false;
        cpu->r[1] |= 8u;
        atomic_fetch_add_explicit(&input_generation, 1, memory_order_release);
    }
    pthread_mutex_unlock(&switch_lock);
    if (trace && pressed)
        fprintf(stderr, "nova-camera-switch request frame=%" PRIu64 " object=%08" PRIx32 " mode=%" PRIu32 "\n",
                frame, button, mode);
}

void nova_camera_switch_dispatch(Cpu *cpu)
{
    if (getenv("NOVA_PC_CAMERA_SWITCH_SCRIPT") || getenv("NOVA_PC_CAMERA_SWITCH_KEYS_FRAME") || getenv("NOVA_PC_PLAYER_TRACE"))
        fprintf(stderr, "nova-camera-switch native frame=%" PRIu64 " object=%08" PRIx32 " mode=%" PRIu32 "\n",
                display_frames(), cpu->r[0], RD32(cpu->r[0] + 0x24u));
}
