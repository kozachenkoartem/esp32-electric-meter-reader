#include "pulse_restart_control.h"

bool pulse_restart_request(pulse_restart_control_t *control, uint32_t *ticket)
{
    if (control->phase != PULSE_RUNNING || control->generation == UINT32_MAX) return false;
    *ticket = ++control->generation;
    control->phase = PULSE_PAUSE_REQUESTED;
    return true;
}

bool pulse_restart_acknowledge(pulse_restart_control_t *control, uint32_t ticket)
{
    if (!ticket || ticket != control->generation || control->phase != PULSE_PAUSE_REQUESTED) return false;
    control->phase = PULSE_PAUSED;
    return true;
}

void pulse_restart_cancel(pulse_restart_control_t *control, uint32_t ticket)
{
    if (ticket && ticket == control->generation) control->phase = PULSE_RUNNING;
}

bool pulse_restart_paused(const pulse_restart_control_t *control, uint32_t ticket)
{
    return ticket && ticket == control->generation && control->phase == PULSE_PAUSED;
}
