#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    uint64_t generated, matched, missing, extra, completed_series;
    uint64_t dark_pulses;
    int64_t period_min_us, period_max_us, width_min_us, width_max_us;
    unsigned rate_millihz, width_us;
    bool active, finished, timing_error;
} bench_snapshot_t;
typedef struct {
    uint64_t generated, matched, missing, extra;
    int64_t period_min_us, period_max_us, high_min_us, high_max_us;
    unsigned rate_millihz, width_us;
    bool timing_error;
} bench_result_t;
esp_err_t bench_generator_start(void);
void bench_generator_observe(int64_t timestamp_us);
void bench_generator_snapshot(bench_snapshot_t *snapshot);
bool bench_generator_result(unsigned index, bench_result_t *result);
