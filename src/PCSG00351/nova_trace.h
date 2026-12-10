#ifndef NOVA_TRACE_H
#define NOVA_TRACE_H

#include "rt.h"

typedef enum NovaTraceSite {
    NOVA_TRACE_ASKA,
    NOVA_TRACE_FRAME,
    NOVA_TRACE_CLOCK,
    NOVA_TRACE_UPDATE_BEGIN,
    NOVA_TRACE_UPDATE_END,
    NOVA_TRACE_CAMERA_LAYER,
    NOVA_TRACE_CAMERA_SUBLAYER,
    NOVA_TRACE_SITE_COUNT
} NovaTraceSite;

void nova_trace_guest(Cpu *cpu, NovaTraceSite site);
void nova_trace_window(void);

#endif
