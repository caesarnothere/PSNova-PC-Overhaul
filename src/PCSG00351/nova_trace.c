#include "nova_trace.h"

#include "overlay.h"
#include <SDL3/SDL.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

extern uint64_t display_frames(void);
extern uint64_t guest_time_us_peek(void);
extern uint32_t recomp_cur_tid(void);
extern const char *recomp_cur_tname(void);

static pthread_once_t trace_once = PTHREAD_ONCE_INIT;
static bool enabled;
static uint64_t test_frame;
static atomic_uint_fast64_t counter[NOVA_TRACE_SITE_COUNT];
static atomic_uint_fast32_t owner[NOVA_TRACE_SITE_COUNT];
static atomic_uint_fast32_t target;
static atomic_uint_fast32_t step;
static atomic_uint_fast32_t input_step;
static _Thread_local struct { uint32_t object, method; } camera[48];

static void trace_init(void)
{
    const char *setting = getenv("NOVA_PC_TRACE");
    enabled = setting && setting[0] == '1';
    setting = getenv("NOVA_PC_F10_TEST_FRAME");
    if (enabled && setting)
        test_frame = strtoull(setting, NULL, 10);
}

void nova_trace_guest(Cpu *cpu, NovaTraceSite site)
{
    pthread_once(&trace_once, trace_init);
    if (!enabled || (site == NOVA_TRACE_ASKA && cpu->r[6] != 0))
        return;

    uint32_t thread = recomp_cur_tid();
    if (thread != atomic_load_explicit(&owner[site], memory_order_relaxed)) {
        atomic_store_explicit(&owner[site], thread, memory_order_relaxed);
        fprintf(stderr, "nova-trace owner site=%u thread=%08" PRIx32 " name=%s lr=%08" PRIx32 "\n",
                site, thread, recomp_cur_tname(), cpu->r[14]);
    }
    if (site == NOVA_TRACE_CLOCK)
        atomic_store_explicit(&input_step, cpu->vfp.s[0], memory_order_relaxed);
    if (site == NOVA_TRACE_UPDATE_BEGIN) {
        uint32_t previous = atomic_exchange_explicit(&target, cpu->r[1], memory_order_relaxed);
        if (previous != cpu->r[1])
            fprintf(stderr, "nova-trace root object=%08" PRIx32 " target=%08" PRIx32 "\n",
                    cpu->r[0], cpu->r[1]);
        atomic_store_explicit(&step, cpu->vfp.s[0], memory_order_relaxed);
    }
    if (site == NOVA_TRACE_CAMERA_LAYER || site == NOVA_TRACE_CAMERA_SUBLAYER) {
        for (size_t i = 0; i < sizeof camera / sizeof camera[0]; ++i) {
            if (camera[i].object == cpu->r[0] && camera[i].method == cpu->r[1])
                break;
            if (camera[i].object)
                continue;
            camera[i].object = cpu->r[0];
            camera[i].method = cpu->r[1];
            fprintf(stderr, "nova-trace camera site=%u frame=%" PRIu64 " object=%08" PRIx32
                    " vtable=%08" PRIx32 " method=%08" PRIx32 "\n",
                    site, display_frames(), cpu->r[0], RD32(cpu->r[0]), cpu->r[1]);
            break;
        }
    }
    atomic_fetch_add_explicit(&counter[site], 1, memory_order_relaxed);
}

static void sample(const char *event, uint64_t ticks, uint64_t frame, int paused)
{
    uint64_t counts[NOVA_TRACE_SITE_COUNT];
    for (size_t i = 0; i < NOVA_TRACE_SITE_COUNT; ++i)
        counts[i] = atomic_load_explicit(&counter[i], memory_order_relaxed);
    uint32_t bits = atomic_load_explicit(&step, memory_order_relaxed);
    float delta;
    memcpy(&delta, &bits, sizeof delta);
    bits = atomic_load_explicit(&input_step, memory_order_relaxed);
    float raw_delta;
    memcpy(&raw_delta, &bits, sizeof raw_delta);
    fprintf(stderr, "nova-trace %s host_ms=%" PRIu64 " game_us=%" PRIu64 " present=%" PRIu64
            " paused=%d aska=%" PRIu64 " frame=%" PRIu64 " clock=%" PRIu64
            " enter=%" PRIu64 " leave=%" PRIu64 " dt=%.5f clock_dt=%.5f\n",
            event, ticks, guest_time_us_peek(), frame, paused, counts[NOVA_TRACE_ASKA],
            counts[NOVA_TRACE_FRAME], counts[NOVA_TRACE_CLOCK], counts[NOVA_TRACE_UPDATE_BEGIN],
            counts[NOVA_TRACE_UPDATE_END], delta, raw_delta);
}

/* The test uses the same overlay operation as F10 with the real clock and window loop. */
void nova_trace_window(void)
{
    pthread_once(&trace_once, trace_init);
    if (!enabled)
        return;

    static const uint64_t lengths_ms[] = {1000, 10000, 60000};
    static size_t test_index;
    static uint64_t deadline;
    static uint64_t last_sample;
    static int previous = -1;
    const uint64_t now = SDL_GetTicks();
    const uint64_t frame = display_frames();
    if (test_frame && frame >= test_frame && test_index < sizeof lengths_ms / sizeof lengths_ms[0]) {
        if (deadline && now >= deadline) {
            if (overlay_is_open())
                overlay_toggle();
            deadline = 0;
            ++test_index;
            test_frame = frame + 120;
        } else if (!deadline && !overlay_dialog_active() && !overlay_game_paused()) {
            overlay_toggle();
            if (overlay_is_open())
                deadline = now + lengths_ms[test_index];
        }
    }
    const int paused = overlay_game_paused();
    if (paused != previous || now - last_sample >= 250) {
        sample(paused != previous ? "edge" : "tick", now, frame, paused);
        last_sample = now;
        previous = paused;
    }
}
