#include <inttypes.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "pulse_logic.h"

enum {
    kQueueLength = 512,
    kSampleCapacity = 512,
    kSampleFlashes = 5,
    kReceivedCapacity = CONFIG_OPTICAL_PULSES_PER_SERIES * 2 + 128,
    kTaskStackSize = 4096,
    kTaskPriority = 5,
    kStatisticsMs = 10000,
    kDarkMs = 2000,
    kMatchWindowUs = 15000,
    kMinimumOffUs = 5000,
};
static const char *const kLogTag = "optical_test";
static const gpio_num_t kLedGpio = GPIO_NUM_5;
static const gpio_num_t kInputGpio = GPIO_NUM_4;
static const uint32_t kRatesMilliHz[] = {20000, 18400, 15000, 10000, 5000, 1000};
static const uint32_t kWidthsUs[] = {10000, 15000, 20000};
static const pulse_filter_config_t kFilterConfig = {
    CONFIG_OPTICAL_LOW_STABLE_US, CONFIG_OPTICAL_HIGH_STABLE_US, CONFIG_OPTICAL_MIN_START_US,
};

typedef struct { int64_t timestamp_us; int level; } edge_event_t;
typedef struct {
    edge_event_t edge;
    int64_t delta_us;
    int64_t flash_delta_us;
    int64_t level_duration_us;
    unsigned flash;
    int previous_level;
    bool accepted;
} edge_sample_t;
typedef struct {
    uint64_t generated, received, falling, rising, duplicates, overflows;
    uint64_t histogram[7], falling_histogram[7], timestamp_errors, storage_overflows;
    int64_t last_edge_us, last_falling_us, last_received_us, last_interval_us;
    int64_t min_interval_us, max_interval_us, min_period_us, max_period_us;
    int64_t min_width_us, max_width_us, previous_generated_us, level_since_us;
    int previous_level;
    unsigned series, rate_millihz, width_us, samples;
    bool active, timing_error, counter_overflow;
} stats_t;

static QueueHandle_t s_events;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static stats_t s_stats;
static pulse_filter_t s_filter;
static int64_t s_generated[CONFIG_OPTICAL_PULSES_PER_SERIES];
static int64_t s_received[kReceivedCapacity];
static edge_sample_t s_samples[kSampleCapacity];
static uint64_t s_dark_edges, s_dark_pulses, s_total_queue_overflows;

static void increment(uint64_t *value)
{
    if (*value != UINT64_MAX) ++*value;
    else s_stats.counter_overflow = true;
}

static unsigned histogram_bin(int64_t delta_us)
{
    static const int64_t boundaries[] = {1000, 5000, 10000, 20000, 30000, 50000};
    unsigned bin = 0;
    while (bin < 6 && delta_us >= boundaries[bin]) ++bin;
    return bin;
}

static void IRAM_ATTR input_isr(void *arg)
{
    const edge_event_t event = {esp_timer_get_time(), gpio_get_level(kInputGpio)};
    BaseType_t woken = pdFALSE;
    if (xQueueSendFromISR(s_events, &event, &woken) != pdPASS) {
        portENTER_CRITICAL_ISR(&s_lock);
        if (s_total_queue_overflows != UINT64_MAX) ++s_total_queue_overflows;
        else s_stats.counter_overflow = true;
        if (s_stats.active && s_stats.overflows != UINT64_MAX) ++s_stats.overflows;
        portEXIT_CRITICAL_ISR(&s_lock);
    }
    if (woken) portYIELD_FROM_ISR();
}

// Вызывается только под общей блокировкой; входной фильтр не знает о генераторе.
static void accept_pulse(int64_t timestamp_us)
{
    if (!s_stats.active) {
        increment(&s_dark_pulses);
        return;
    }
    if (s_stats.received < kReceivedCapacity) s_received[s_stats.received] = timestamp_us;
    else increment(&s_stats.storage_overflows);
    increment(&s_stats.received);
    if (s_stats.last_received_us) {
        const int64_t interval = timestamp_us - s_stats.last_received_us;
        s_stats.last_interval_us = interval;
        if (!s_stats.min_interval_us || interval < s_stats.min_interval_us) s_stats.min_interval_us = interval;
        if (interval > s_stats.max_interval_us) s_stats.max_interval_us = interval;
    }
    s_stats.last_received_us = timestamp_us;
    for (unsigned i = 0; i < s_stats.samples; ++i) {
        if (s_samples[i].edge.timestamp_us == timestamp_us) s_samples[i].accepted = true;
    }
}

static void receiver_task(void *arg)
{
    edge_event_t event;
    while (true) {
        const bool got_event = xQueueReceive(s_events, &event, pdMS_TO_TICKS(1)) == pdPASS;
        int64_t pulse_start_us;
        portENTER_CRITICAL(&s_lock);
        if (!got_event) {
            // Не подтверждаем LOW/HIGH, если уже ожидает необработанное изменение.
            if (uxQueueMessagesWaiting(s_events) == 0 && gpio_get_level(kInputGpio) == s_filter.level &&
                pulse_filter_advance(&s_filter, esp_timer_get_time(), &pulse_start_us)) accept_pulse(pulse_start_us);
        } else if (event.timestamp_us >= s_filter.changed_us) {
            if (s_stats.active) {
                if (event.level) increment(&s_stats.rising);
                else {
                    increment(&s_stats.falling);
                    if (s_stats.last_falling_us) increment(&s_stats.falling_histogram[histogram_bin(event.timestamp_us - s_stats.last_falling_us)]);
                    s_stats.last_falling_us = event.timestamp_us;
                }
                if (s_stats.last_edge_us) increment(&s_stats.histogram[histogram_bin(event.timestamp_us - s_stats.last_edge_us)]);
                if (s_stats.previous_level == event.level) increment(&s_stats.duplicates);
#if CONFIG_OPTICAL_DIAGNOSTICS
                if (s_stats.generated <= kSampleFlashes) {
                    if (s_stats.samples < kSampleCapacity) {
                        uint32_t flash = 0;
                        for (uint32_t i = 0; i < s_stats.generated; ++i) {
                            if (s_generated[i] <= event.timestamp_us) flash = i + 1;
                        }
                        s_samples[s_stats.samples++] = (edge_sample_t){
                            .edge = event,
                            .delta_us = s_stats.last_edge_us ? event.timestamp_us - s_stats.last_edge_us : -1,
                            .flash_delta_us = flash ? event.timestamp_us - s_generated[flash - 1] : -1,
                            .level_duration_us = event.timestamp_us - s_stats.level_since_us,
                            .flash = flash,
                            .previous_level = s_stats.previous_level,
                        };
                    } else increment(&s_stats.storage_overflows);
                }
#endif
                s_stats.last_edge_us = event.timestamp_us;
                if (event.level != s_stats.previous_level) s_stats.level_since_us = event.timestamp_us;
                s_stats.previous_level = event.level;
            } else increment(&s_dark_edges);
            if (pulse_filter_edge(&s_filter, event.timestamp_us, event.level, &pulse_start_us)) accept_pulse(pulse_start_us);
        } else if (s_stats.active) increment(&s_stats.timestamp_errors);
        portEXIT_CRITICAL(&s_lock);
    }
}

static void wake_generator(void *arg)
{
    xTaskNotifyGive((TaskHandle_t)arg);
}

static void wait_until(esp_timer_handle_t timer, int64_t deadline_us)
{
    int64_t remaining;
    while ((remaining = deadline_us - esp_timer_get_time()) > 0) {
        ESP_ERROR_CHECK(esp_timer_start_once(timer, remaining));
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

static void print_histogram(const char *name, const uint64_t *bins)
{
    printf("HIST %s 0-1ms=%" PRIu64 " 1-5ms=%" PRIu64 " 5-10ms=%" PRIu64
           " 10-20ms=%" PRIu64 " 20-30ms=%" PRIu64 " 30-50ms=%" PRIu64 " >=50ms=%" PRIu64 "\n",
           name, bins[0], bins[1], bins[2], bins[3], bins[4], bins[5], bins[6]);
}

static void finish_series(void)
{
    stats_t snapshot;
    uint64_t dark_edges, dark_pulses, total_overflows;
    portENTER_CRITICAL(&s_lock);
    s_stats.active = false;
    snapshot = s_stats;
    dark_edges = s_dark_edges;
    dark_pulses = s_dark_pulses;
    total_overflows = s_total_queue_overflows;
    portEXIT_CRITICAL(&s_lock);
    uint64_t matches = 0, extras = 0, generated_index = 0;
    int64_t min_delay = INT64_MAX, max_delay = 0;
    for (uint64_t i = 0; i < snapshot.received && i < kReceivedCapacity; ++i) {
        while (generated_index < snapshot.generated && s_received[i] - s_generated[generated_index] > kMatchWindowUs) ++generated_index;
        int64_t delay;
        if (generated_index < snapshot.generated && pulse_logic_match_generated(s_received[i], s_generated[generated_index], kMatchWindowUs, &delay)) {
            ++matches;
            ++generated_index;
            if (delay < min_delay) min_delay = delay;
            if (delay > max_delay) max_delay = delay;
        } else ++extras;
    }
    const uint64_t missing = snapshot.generated - matches;
    const bool pass = snapshot.generated == CONFIG_OPTICAL_PULSES_PER_SERIES && !missing && !extras &&
                      !total_overflows && !snapshot.storage_overflows && !snapshot.timestamp_errors &&
                      !snapshot.counter_overflow && !snapshot.timing_error && !dark_edges && !dark_pulses;
    printf("RESULT series=%u rate_mHz=%u width_us=%u generated=%" PRIu64 " received=%" PRIu64
           " matched=%" PRIu64 " missing=%" PRIu64 " extra=%" PRIu64 " falling=%" PRIu64
           " rising=%" PRIu64 " rejected_falling=%" PRIu64 " duplicates=%" PRIu64
           " overflows=%" PRIu64 " storage_overflows=%" PRIu64 " timestamp_errors=%" PRIu64
           " timing_error=%d counter_overflow=%d dark_edges=%" PRIu64 " dark_pulses=%" PRIu64 " verdict=%s\n",
           snapshot.series, snapshot.rate_millihz, snapshot.width_us, snapshot.generated, snapshot.received,
           matches, missing, extras, snapshot.falling, snapshot.rising,
           snapshot.falling >= snapshot.received ? snapshot.falling - snapshot.received : 0,
           snapshot.duplicates, total_overflows, snapshot.storage_overflows, snapshot.timestamp_errors,
           snapshot.timing_error, snapshot.counter_overflow, dark_edges, dark_pulses, pass ? "PASS" : "FAIL");
    printf("TIMING interval_min_us=%" PRIi64 " interval_max_us=%" PRIi64 " delay_min_us=%" PRIi64
           " delay_max_us=%" PRIi64 " period_min_us=%" PRIi64 " period_max_us=%" PRIi64
           " width_min_us=%" PRIi64 " width_max_us=%" PRIi64 "\n",
           snapshot.min_interval_us, snapshot.max_interval_us, matches ? min_delay : -1, max_delay,
           snapshot.min_period_us, snapshot.max_period_us, snapshot.min_width_us, snapshot.max_width_us);
    print_histogram("edges", snapshot.histogram);
    print_histogram("falling", snapshot.falling_histogram);
#if CONFIG_OPTICAL_DIAGNOSTICS
    printf("SAMPLES series=%u: t_us,level,edge_dt_us,flash,flash_dt_us,previous_level,level_duration_us,accepted\n", snapshot.series);
    for (uint32_t i = 0; i < snapshot.samples; ++i) {
        const edge_sample_t *s = &s_samples[i];
        printf("EDGE,%" PRIi64 ",%d,%" PRIi64 ",%u,%" PRIi64 ",%d,%" PRIi64 ",%d\n",
               s->edge.timestamp_us, s->edge.level, s->delta_us, s->flash, s->flash_delta_us,
               s->previous_level, s->level_duration_us, s->accepted);
    }
#endif
}

static void generator_task(void *arg)
{
    esp_timer_handle_t timer;
    const esp_timer_create_args_t timer_args = {.callback = wake_generator, .arg = xTaskGetCurrentTaskHandle(), .name = "generator_wakeup"};
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &timer));
    vTaskDelay(pdMS_TO_TICKS(1000));
    unsigned series = 0;
    for (unsigned rate = 0; rate < sizeof(kRatesMilliHz) / sizeof(kRatesMilliHz[0]); ++rate) {
        for (unsigned width = 0; width < sizeof(kWidthsUs) / sizeof(kWidthsUs[0]); ++width) {
            const unsigned rate_millihz = kRatesMilliHz[rate];
            const unsigned width_us = kWidthsUs[width];
            portENTER_CRITICAL(&s_lock);
            s_dark_edges = s_dark_pulses = 0;
            portEXIT_CRITICAL(&s_lock);
            vTaskDelay(pdMS_TO_TICKS(kDarkMs));
            const int64_t epoch_us = esp_timer_get_time() + 100000;
            portENTER_CRITICAL(&s_lock);
            s_stats = (stats_t){.active = true, .series = ++series, .rate_millihz = rate_millihz,
                               .width_us = width_us, .previous_level = gpio_get_level(kInputGpio),
                               .level_since_us = esp_timer_get_time()};
            portEXIT_CRITICAL(&s_lock);
            printf("BEGIN series=%u rate_mHz=%u width_us=%u count=%d\n", series, rate_millihz, width_us, CONFIG_OPTICAL_PULSES_PER_SERIES);
            for (uint64_t i = 0; i < CONFIG_OPTICAL_PULSES_PER_SERIES; ++i) {
                const int64_t deadline = epoch_us + (int64_t)(i * 1000000000ULL / rate_millihz);
                const int64_t next = epoch_us + (int64_t)((i + 1) * 1000000000ULL / rate_millihz);
                wait_until(timer, deadline);
                portENTER_CRITICAL(&s_lock);
                const int64_t start = esp_timer_get_time();
                if (start + width_us + kMinimumOffUs >= next) {
                    s_stats.timing_error = true;
                    portEXIT_CRITICAL(&s_lock);
                    break;
                }
                ESP_ERROR_CHECK(gpio_set_level(kLedGpio, 1));
                s_generated[i] = start;
                increment(&s_stats.generated);
                if (i) {
                    const int64_t period = start - s_stats.previous_generated_us;
                    if (!s_stats.min_period_us || period < s_stats.min_period_us) s_stats.min_period_us = period;
                    if (period > s_stats.max_period_us) s_stats.max_period_us = period;
                }
                s_stats.previous_generated_us = start;
                portEXIT_CRITICAL(&s_lock);
                wait_until(timer, start + width_us);
                ESP_ERROR_CHECK(gpio_set_level(kLedGpio, 0));
                const int64_t actual_width = esp_timer_get_time() - start;
                portENTER_CRITICAL(&s_lock);
                if (!s_stats.min_width_us || actual_width < s_stats.min_width_us) s_stats.min_width_us = actual_width;
                if (actual_width > s_stats.max_width_us) s_stats.max_width_us = actual_width;
                if (actual_width + kMinimumOffUs >= next - start) s_stats.timing_error = true;
                portEXIT_CRITICAL(&s_lock);
                wait_until(timer, next);
            }
            // После остановки LOW выдерживается дольше максимальной задержки тракта.
            vTaskDelay(pdMS_TO_TICKS(100));
            finish_series();
        }
    }
    portENTER_CRITICAL(&s_lock);
    s_dark_edges = s_dark_pulses = 0;
    portEXIT_CRITICAL(&s_lock);
    vTaskDelay(pdMS_TO_TICKS(kDarkMs));
    portENTER_CRITICAL(&s_lock);
    const uint64_t dark_edges = s_dark_edges, dark_pulses = s_dark_pulses;
    portEXIT_CRITICAL(&s_lock);
    printf("DARK_FINAL edges=%" PRIu64 " pulses=%" PRIu64 " duration_ms=%d\n", dark_edges, dark_pulses, kDarkMs);
    printf("MATRIX_DONE series=%u\n", series);
    ESP_ERROR_CHECK(esp_timer_delete(timer));
    vTaskDelete(NULL);
}

static void statistics_task(void *arg)
{
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(kStatisticsMs));
        stats_t snapshot;
        portENTER_CRITICAL(&s_lock);
        snapshot = s_stats;
        portEXIT_CRITICAL(&s_lock);
        ESP_LOGI(kLogTag, "[OPTICAL TEST] uptime_us=%" PRIi64 " series=%u generated=%" PRIu64 " received=%" PRIu64 " interval_us=%" PRIi64 " overflows=%" PRIu64,
                 esp_timer_get_time(), snapshot.series, snapshot.generated, snapshot.received, snapshot.last_interval_us, snapshot.overflows);
    }
}

void app_main(void)
{
    const gpio_config_t led = {.pin_bit_mask = 1ULL << kLedGpio, .mode = GPIO_MODE_OUTPUT, .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE, .intr_type = GPIO_INTR_DISABLE};
    const gpio_config_t input = {.pin_bit_mask = 1ULL << kInputGpio, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE, .intr_type = GPIO_INTR_DISABLE};
    ESP_ERROR_CHECK(gpio_set_level(kLedGpio, 0));
    ESP_ERROR_CHECK(gpio_config(&led));
    ESP_ERROR_CHECK(gpio_config(&input));
    pulse_filter_init(&s_filter, kFilterConfig, esp_timer_get_time(), gpio_get_level(kInputGpio));
    s_events = xQueueCreate(kQueueLength, sizeof(edge_event_t));
    ESP_ERROR_CHECK(s_events ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(receiver_task, "receiver", kTaskStackSize, NULL, kTaskPriority + 1, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(kInputGpio, input_isr, NULL));
    ESP_ERROR_CHECK(gpio_set_intr_type(kInputGpio, GPIO_INTR_ANYEDGE));
    ESP_ERROR_CHECK(gpio_intr_enable(kInputGpio));
    ESP_ERROR_CHECK(xTaskCreate(generator_task, "generator", kTaskStackSize, NULL, kTaskPriority, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(statistics_task, "statistics", kTaskStackSize, NULL, kTaskPriority - 1, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(kLogTag, "GPIO5 generator, GPIO4 sampled edges; stable LOW=%d HIGH=%d min_start=%d us", CONFIG_OPTICAL_LOW_STABLE_US, CONFIG_OPTICAL_HIGH_STABLE_US, CONFIG_OPTICAL_MIN_START_US);
}
