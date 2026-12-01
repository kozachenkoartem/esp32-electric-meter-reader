#include "pulse_counter.h"
#include "pulse_logic.h"
#include "pulse_restart_control.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

enum { kInput = GPIO_NUM_4, kQueueLength = 512, kStackBytes = 4096 };
typedef struct { int64_t timestamp_us; int level; unsigned trace_index; } edge_t;
static DRAM_ATTR StaticQueue_t s_queue_control;
static DRAM_ATTR uint8_t s_queue_storage[kQueueLength * sizeof(edge_t)];
static DRAM_ATTR QueueHandle_t s_queue;
static DRAM_ATTR portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR pulse_counter_snapshot_t s_stats;
static StaticTask_t s_task_control;
static StackType_t s_stack[kStackBytes / sizeof(StackType_t)];
static pulse_counter_callback_t s_callback;
static TaskHandle_t s_receiver_task;
static pulse_restart_control_t s_restart;
#if CONFIG_METER_TEST_TRACE
static DRAM_ATTR pulse_trace_t s_trace[512];
static DRAM_ATTR unsigned s_trace_count;
#endif

static void IRAM_ATTR pulse_input_isr(void *arg)
{
    edge_t event = {.timestamp_us = esp_timer_get_time(), .level = gpio_get_level(kInput), .trace_index = 512};
#if CONFIG_METER_TEST_TRACE
    if (s_trace_count < 512) {
        event.trace_index = s_trace_count++;
        s_trace[event.trace_index].timestamp_us = event.timestamp_us;
        s_trace[event.trace_index].level = event.level;
        s_trace[event.trace_index].led_level = gpio_get_level(GPIO_NUM_5);
    }
#endif
    BaseType_t woken = pdFALSE;
    portENTER_CRITICAL_ISR(&s_lock);
    if (s_stats.captured_edges != UINT64_MAX) ++s_stats.captured_edges;
    else s_stats.integrity_fault = true;
    portEXIT_CRITICAL_ISR(&s_lock);
    if (xQueueSendFromISR(s_queue, &event, &woken) != pdPASS) {
        portENTER_CRITICAL_ISR(&s_lock);
        if (s_stats.queue_overflows != UINT64_MAX) ++s_stats.queue_overflows;
        s_stats.integrity_fault = true;
        portEXIT_CRITICAL_ISR(&s_lock);
    }
    if (woken) portYIELD_FROM_ISR();
}

static void count_event(uint64_t *counter)
{
    if (*counter != UINT64_MAX) ++*counter;
    else s_stats.integrity_fault = true;
}

static void receiver(void *arg)
{
    pulse_filter_t filter;
    const pulse_filter_config_t config = {CONFIG_OPTICAL_LOW_STABLE_US, CONFIG_OPTICAL_HIGH_STABLE_US, CONFIG_OPTICAL_MIN_START_US};
    pulse_filter_init(&filter, config, esp_timer_get_time(), gpio_get_level(kInput));
    edge_t edge;
    while (true) {
        // Барьер расположен между завершённым callback и чтением следующего события.
        portENTER_CRITICAL(&s_lock);
        if (s_restart.phase == PULSE_PAUSE_REQUESTED && pulse_restart_acknowledge(&s_restart,s_restart.generation)) {
            s_stats.processing_paused = true;
            s_stats.restart_cutoff_us = esp_timer_get_time();
        }
        bool paused = s_restart.phase == PULSE_PAUSED;
        portEXIT_CRITICAL(&s_lock);
        if (paused) { ulTaskNotifyTake(pdTRUE,portMAX_DELAY); continue; }
        bool got_edge = xQueueReceive(s_queue, &edge, pdMS_TO_TICKS(1)) == pdPASS;
        bool accepted = false;
        int64_t start_us = 0;
        portENTER_CRITICAL(&s_lock);
        unsigned queued = uxQueueMessagesWaiting(s_queue) + (got_edge ? 1 : 0);
        if (queued > kQueueLength) queued = kQueueLength;
        if (queued > s_stats.queue_high_water) s_stats.queue_high_water = queued;
        if (got_edge) {
#if CONFIG_METER_TEST_TRACE
            if (edge.trace_index < 512) {
                s_trace[edge.trace_index].processed_us = esp_timer_get_time();
                s_trace[edge.trace_index].before_level = filter.level;
                s_trace[edge.trace_index].before_armed = filter.armed;
                s_trace[edge.trace_index].changed_us = filter.changed_us;
            }
#endif
            if (edge.timestamp_us < filter.changed_us) {
                count_event(&s_stats.timestamp_errors);
                s_stats.integrity_fault = true;
            } else {
                if (edge.level) count_event(&s_stats.rising);
                else count_event(&s_stats.falling);
                if (edge.level == filter.level) count_event(&s_stats.repeats);
                accepted = pulse_filter_edge(&filter, edge.timestamp_us, edge.level, &start_us);
#if CONFIG_METER_TEST_TRACE
                if (edge.trace_index < 512) s_trace[edge.trace_index].accepted = accepted;
#endif
            }
        } else if (!queued) {
            int level = gpio_get_level(kInput);
            if (level != filter.level) count_event(&s_stats.level_mismatches);
            accepted = pulse_filter_observe(&filter, esp_timer_get_time(), level, &start_us);
        }
        if (accepted) {
            count_event(&s_stats.accepted);
            s_stats.last_interval_us = s_stats.last_pulse_us ? start_us - s_stats.last_pulse_us : 0;
            s_stats.last_pulse_us = start_us;
        }
        s_stats.rejected = s_stats.falling > s_stats.accepted ? s_stats.falling - s_stats.accepted : 0;
        if (!filter.valid) s_stats.integrity_fault = true;
        portEXIT_CRITICAL(&s_lock);
        if (accepted && s_callback) s_callback(start_us);
    }
}

esp_err_t pulse_counter_start(pulse_counter_callback_t callback)
{
    s_callback = callback;
    const gpio_config_t config = {.pin_bit_mask = 1ULL << kInput, .mode = GPIO_MODE_INPUT,
#if CONFIG_METER_TEST_MODE && CONFIG_METER_TEST_INPUT_PULLUP
        .pull_up_en = GPIO_PULLUP_ENABLE,
#else
        .pull_up_en = GPIO_PULLUP_DISABLE,
#endif
        .pull_down_en = GPIO_PULLDOWN_DISABLE, .intr_type = GPIO_INTR_DISABLE};
    esp_err_t error = gpio_config(&config);
    if (error != ESP_OK) return error;
    s_queue = xQueueCreateStatic(kQueueLength, sizeof(edge_t), s_queue_storage, &s_queue_control);
    if (!s_queue) return ESP_ERR_NO_MEM;
    // Приём короткого LOW должен опережать Wi-Fi driver task (приоритет 23).
    s_receiver_task = xTaskCreateStatic(receiver, "pulse_receiver", sizeof(s_stack), NULL, configMAX_PRIORITIES - 1, s_stack, &s_task_control);
    if (!s_receiver_task) return ESP_ERR_NO_MEM;
    error = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (error != ESP_OK) return error;
    error = gpio_isr_handler_add(kInput, pulse_input_isr, NULL);
    if (error != ESP_OK) return error;
    error = gpio_set_intr_type(kInput, GPIO_INTR_ANYEDGE);
    return error == ESP_OK ? gpio_intr_enable(kInput) : error;
}

esp_err_t pulse_counter_pause_for_restart(uint32_t timeout_ms, uint32_t *ticket)
{
    if (!ticket || !timeout_ms) return ESP_ERR_INVALID_ARG;
    *ticket = 0;
    if (!s_receiver_task) return ESP_ERR_INVALID_STATE;
    uint32_t request = 0;
    portENTER_CRITICAL(&s_lock);
    bool granted = pulse_restart_request(&s_restart,&request);
    portEXIT_CRITICAL(&s_lock);
    if (!granted) return ESP_ERR_INVALID_STATE;
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    xTaskNotifyGive(s_receiver_task);
    for (;;) {
        const int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s_lock);
        bool acknowledged = pulse_restart_paused(&s_restart,request);
        if (now >= deadline) {
            pulse_restart_cancel(&s_restart,request);
            s_stats.processing_paused = s_restart.phase == PULSE_PAUSED;
            portEXIT_CRITICAL(&s_lock);
            xTaskNotifyGive(s_receiver_task);
            return ESP_ERR_TIMEOUT;
        }
        portEXIT_CRITICAL(&s_lock);
        if (acknowledged) { *ticket = request; return ESP_OK; }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void pulse_counter_resume_after_failed_restart(uint32_t ticket)
{
    portENTER_CRITICAL(&s_lock);
    pulse_restart_cancel(&s_restart,ticket);
    s_stats.processing_paused = s_restart.phase == PULSE_PAUSED;
    portEXIT_CRITICAL(&s_lock);
    if (s_receiver_task) xTaskNotifyGive(s_receiver_task);
}

void pulse_counter_snapshot(pulse_counter_snapshot_t *snapshot)
{
    portENTER_CRITICAL(&s_lock);
    *snapshot = s_stats;
    portEXIT_CRITICAL(&s_lock);
}

bool pulse_counter_integrity_fault(void)
{
    portENTER_CRITICAL(&s_lock);
    bool fault = s_stats.integrity_fault;
    portEXIT_CRITICAL(&s_lock);
    return fault;
}

bool pulse_counter_trace(unsigned index, pulse_trace_t *event)
{
#if CONFIG_METER_TEST_TRACE
    portENTER_CRITICAL(&s_lock);
    bool exists = index < s_trace_count;
    if (exists) *event = s_trace[index];
    portEXIT_CRITICAL(&s_lock);
    return exists;
#else
    (void)index; (void)event;
    return false;
#endif
}
