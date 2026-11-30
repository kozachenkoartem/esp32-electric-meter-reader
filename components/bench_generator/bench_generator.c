#include "bench_generator.h"
#include "sdkconfig.h"
#if CONFIG_METER_BENCH_ENABLED
#include <inttypes.h>
#include <stdio.h>
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum { kLed = GPIO_NUM_5, kRing = 64, kMatchUs = 15000, kToleranceUs = 100 };
static DRAM_ATTR portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR bench_snapshot_t s_stats;
static DRAM_ATTR int64_t s_starts[kRing];
static DRAM_ATTR unsigned s_head, s_count, s_trial_generated;
static DRAM_ATTR uint64_t s_deadline, s_period, s_remainder, s_fraction;
static DRAM_ATTR unsigned s_rate, s_width, s_target;
static DRAM_ATTR int64_t s_previous_start, s_high_started;
static DRAM_ATTR bool s_high, s_running;
static bench_result_t s_results[12];

static bool IRAM_ATTR alarm_callback(gptimer_handle_t timer, const gptimer_alarm_event_data_t *data, void *context)
{
    bool stop = false;
    portENTER_CRITICAL_ISR(&s_lock);
    if (data->count_value > data->alarm_value + kToleranceUs) s_stats.timing_error = true;
    int64_t now = esp_timer_get_time();
    if (!s_high) {
        if (!s_running || s_trial_generated >= s_target) {
            stop = true;
        } else {
            gpio_set_level(kLed, 1);
            s_high_started = now;
            if (s_previous_start) {
                int64_t period = now - s_previous_start;
                if (!s_stats.period_min_us || period < s_stats.period_min_us) s_stats.period_min_us = period;
                if (period > s_stats.period_max_us) s_stats.period_max_us = period;
            }
            s_previous_start = now;
            if (s_count == kRing) { ++s_stats.missing; s_head = (s_head + 1) % kRing; --s_count; }
            s_starts[(s_head + s_count) % kRing] = now;
            ++s_count;
            ++s_trial_generated;
            ++s_stats.generated;
            s_high = true;
            s_deadline += s_width;
        }
    } else {
        gpio_set_level(kLed, 0);
        int64_t width = now - s_high_started;
        if (!s_stats.width_min_us || width < s_stats.width_min_us) s_stats.width_min_us = width;
        if (width > s_stats.width_max_us) s_stats.width_max_us = width;
        s_high = false;
        if (s_trial_generated >= s_target) stop = true;
        else {
            s_deadline += s_period - s_width;
            s_fraction += s_remainder;
            if (s_fraction >= s_rate) { ++s_deadline; s_fraction -= s_rate; }
        }
    }
    if (s_stats.timing_error) stop = true;
    if (stop) {
        gpio_set_level(kLed, 0);
        s_running = false;
        s_high = false;
    }
    uint64_t next_deadline = s_deadline;
    portEXIT_CRITICAL_ISR(&s_lock);
    if (stop) {
        gptimer_stop(timer);
    } else {
        gptimer_alarm_config_t next = {.alarm_count = next_deadline};
        if (gptimer_set_alarm_action(timer, &next) != ESP_OK) {
            gpio_set_level(kLed, 0);
            portENTER_CRITICAL_ISR(&s_lock);
            s_stats.timing_error = true;
            s_running = false;
            portEXIT_CRITICAL_ISR(&s_lock);
            gptimer_stop(timer);
        }
    }
    return false;
}

void bench_generator_observe(int64_t timestamp_us)
{
    portENTER_CRITICAL(&s_lock);
    if (s_stats.active) {
        while (s_count && timestamp_us - s_starts[s_head] > kMatchUs) {
            ++s_stats.missing;
            s_head = (s_head + 1) % kRing;
            --s_count;
        }
        if (s_count && timestamp_us >= s_starts[s_head]) {
            ++s_stats.matched;
            s_head = (s_head + 1) % kRing;
            --s_count;
        } else ++s_stats.extra;
    } else ++s_stats.dark_pulses;
    portEXIT_CRITICAL(&s_lock);
}

void bench_generator_snapshot(bench_snapshot_t *snapshot)
{
    portENTER_CRITICAL(&s_lock);
    *snapshot = s_stats;
    portEXIT_CRITICAL(&s_lock);
}

bool bench_generator_result(unsigned index, bench_result_t *result)
{
    portENTER_CRITICAL(&s_lock);
    bool exists = index < s_stats.completed_series && index < 12;
    if (exists) *result = s_results[index];
    portEXIT_CRITICAL(&s_lock);
    return exists;
}

static void bench_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(CONFIG_METER_BENCH_START_DELAY_SECONDS * 1000));
    const unsigned rates[] = {20000, 18400, 10000, 1000};
    const unsigned widths[] = {10000, 15000, 20000};
    gptimer_handle_t timer;
    const gptimer_config_t config = {.clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP, .resolution_hz = 1000000};
    ESP_ERROR_CHECK(gptimer_new_timer(&config, &timer));
    const gptimer_event_callbacks_t callbacks = {.on_alarm = alarm_callback};
    ESP_ERROR_CHECK(gptimer_register_event_callbacks(timer, &callbacks, NULL));
    ESP_ERROR_CHECK(gptimer_enable(timer));
    unsigned rate_count = sizeof(rates) / sizeof(rates[0]);
#if CONFIG_METER_BENCH_QUICK
    rate_count = 1;
#endif
    for (unsigned r = 0; r < rate_count; ++r) {
        for (unsigned w = 0; w < sizeof(widths) / sizeof(widths[0]); ++w) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            bench_snapshot_t before;
            bench_generator_snapshot(&before);
            portENTER_CRITICAL(&s_lock);
            s_rate = rates[r];
            s_width = widths[w];
            s_period = 1000000000ULL / s_rate;
            s_remainder = 1000000000ULL % s_rate;
            s_fraction = 0;
            s_target = CONFIG_OPTICAL_PULSES_PER_SERIES;
            s_stats.rate_millihz = s_rate;
            s_stats.width_us = s_width;
            s_stats.active = true;
            s_stats.period_min_us = s_stats.period_max_us = 0;
            s_stats.width_min_us = s_stats.width_max_us = 0;
            s_previous_start = 0;
            s_trial_generated = s_head = s_count = 0;
            s_deadline = 10000;
            s_running = true;
            portEXIT_CRITICAL(&s_lock);
            ESP_ERROR_CHECK(gptimer_set_raw_count(timer, 0));
            const gptimer_alarm_config_t alarm = {.alarm_count = s_deadline};
            ESP_ERROR_CHECK(gptimer_set_alarm_action(timer, &alarm));
            ESP_ERROR_CHECK(gptimer_start(timer));
            bool running;
            do {
                vTaskDelay(pdMS_TO_TICKS(10));
                portENTER_CRITICAL(&s_lock);
                running = s_running;
                portEXIT_CRITICAL(&s_lock);
            } while (running);
            vTaskDelay(pdMS_TO_TICKS(200));
            portENTER_CRITICAL(&s_lock);
            s_stats.missing += s_count;
            s_count = 0;
            s_stats.active = false;
            if (s_stats.completed_series < 12) {
                s_results[s_stats.completed_series] = (bench_result_t){
                    .generated = s_stats.generated - before.generated, .matched = s_stats.matched - before.matched,
                    .missing = s_stats.missing - before.missing, .extra = s_stats.extra - before.extra,
                    .rate_millihz = rates[r], .width_us = widths[w], .timing_error = s_stats.timing_error,
                    .period_min_us = s_stats.period_min_us, .period_max_us = s_stats.period_max_us,
                    .high_min_us = s_stats.width_min_us, .high_max_us = s_stats.width_max_us,
                };
            }
            ++s_stats.completed_series;
            portEXIT_CRITICAL(&s_lock);
            bench_snapshot_t after;
            bench_generator_snapshot(&after);
            printf("BENCH rate_mHz=%u width_us=%u generated=%" PRIu64 " matched=%" PRIu64 " missing=%" PRIu64 " extra=%" PRIu64 " period_min=%" PRIi64 " period_max=%" PRIi64 " high_min=%" PRIi64 " high_max=%" PRIi64 " timing_error=%d\n",
                   rates[r], widths[w], after.generated - before.generated, after.matched - before.matched,
                   after.missing - before.missing, after.extra - before.extra, after.period_min_us, after.period_max_us,
                   after.width_min_us, after.width_max_us, after.timing_error);
            if (after.timing_error) goto finished;
        }
    }
finished:
    portENTER_CRITICAL(&s_lock);
    s_stats.finished = true;
    portEXIT_CRITICAL(&s_lock);
    ESP_ERROR_CHECK(gptimer_disable(timer));
    ESP_ERROR_CHECK(gptimer_del_timer(timer));
    vTaskDelete(NULL);
}

esp_err_t bench_generator_start(void)
{
    ESP_ERROR_CHECK(gpio_set_level(kLed, 0));
    ESP_ERROR_CHECK(gpio_set_direction(kLed, GPIO_MODE_INPUT_OUTPUT));
    return xTaskCreate(bench_task, "bench", 4096, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
#else
esp_err_t bench_generator_start(void) { return ESP_OK; }
void bench_generator_observe(int64_t timestamp_us) { (void)timestamp_us; }
void bench_generator_snapshot(bench_snapshot_t *snapshot) { *snapshot = (bench_snapshot_t){0}; }
bool bench_generator_result(unsigned index, bench_result_t *result) { (void)index; (void)result; return false; }
#endif
