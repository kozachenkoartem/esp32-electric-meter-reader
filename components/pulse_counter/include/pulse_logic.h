#pragma once

#include <stdbool.h>
#include <stdint.h>

bool pulse_logic_accept_edge(int64_t timestamp_us, int64_t *last_accepted_us, int64_t minimum_interval_us);
bool pulse_logic_match_generated(int64_t received_us, int64_t generated_us, int64_t maximum_delay_us, int64_t *delay_us);

typedef struct {
    int64_t low_stable_us;
    int64_t high_stable_us;
    int64_t minimum_start_us;
} pulse_filter_config_t;

typedef struct {
    pulse_filter_config_t config;
    int64_t changed_us;
    int64_t last_start_us;
    int level;
    bool armed;
    bool have_pulse;
    bool valid;
} pulse_filter_t;

void pulse_filter_init(pulse_filter_t *filter, pulse_filter_config_t config, int64_t now_us, int level);
bool pulse_filter_advance(pulse_filter_t *filter, int64_t now_us, int64_t *pulse_start_us);
bool pulse_filter_edge(pulse_filter_t *filter, int64_t now_us, int level, int64_t *pulse_start_us);
bool pulse_filter_observe(pulse_filter_t *filter, int64_t now_us, int level, int64_t *pulse_start_us);
