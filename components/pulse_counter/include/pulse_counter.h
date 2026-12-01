#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t accepted, falling, rising, repeats, rejected, queue_overflows, timestamp_errors, level_mismatches;
    uint64_t captured_edges;
    int64_t last_pulse_us, last_interval_us;
    uint32_t queue_high_water;
    bool integrity_fault;
    bool processing_paused;
    int64_t restart_cutoff_us;
} pulse_counter_snapshot_t;
typedef void (*pulse_counter_callback_t)(int64_t timestamp_us);
esp_err_t pulse_counter_start(pulse_counter_callback_t callback);
esp_err_t pulse_counter_pause_for_restart(uint32_t timeout_ms, uint32_t *ticket);
void pulse_counter_resume_after_failed_restart(uint32_t ticket);
void pulse_counter_snapshot(pulse_counter_snapshot_t *snapshot);
bool pulse_counter_integrity_fault(void);
typedef struct {
    int64_t timestamp_us, processed_us, changed_us;
    int level, led_level, before_level;
    bool before_armed, accepted;
} pulse_trace_t;
bool pulse_counter_trace(unsigned index, pulse_trace_t *event);
#ifdef __cplusplus
}
#endif
