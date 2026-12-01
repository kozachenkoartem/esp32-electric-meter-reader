#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { PULSE_RUNNING, PULSE_PAUSE_REQUESTED, PULSE_PAUSED } pulse_restart_phase_t;
typedef struct {
    uint32_t generation;
    pulse_restart_phase_t phase;
} pulse_restart_control_t;

bool pulse_restart_request(pulse_restart_control_t *control, uint32_t *ticket);
bool pulse_restart_acknowledge(pulse_restart_control_t *control, uint32_t ticket);
void pulse_restart_cancel(pulse_restart_control_t *control, uint32_t ticket);
bool pulse_restart_paused(const pulse_restart_control_t *control, uint32_t ticket);
