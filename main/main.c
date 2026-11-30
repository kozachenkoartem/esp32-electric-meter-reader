#include <inttypes.h>
#include "bench_generator.h"
#include "meter_state.h"
#include "meter_storage.h"
#include "pulse_counter.h"
#include "device_network.h"
#include "meter_status.h"
#include "meter_telemetry.h"
#include "meter_web.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static void accepted_pulse(int64_t timestamp_us)
{
    if (pulse_counter_integrity_fault()) meter_state_integrity_fault();
    meter_state_pulse(timestamp_us);
    bench_generator_observe(timestamp_us);
}

void app_main(void)
{
    bool configured = meter_state_init();
    meter_state_set_integrity_reader(pulse_counter_integrity_fault);
    meter_status_init();
    ESP_ERROR_CHECK(pulse_counter_start(accepted_pulse));
    if (configured) ESP_ERROR_CHECK(meter_storage_start(true));
    esp_err_t network_error = device_network_start();
    if (network_error != ESP_OK) ESP_LOGE("meter", "Network initialization failed: %s", esp_err_to_name(network_error));
    esp_err_t mqtt_error = meter_telemetry_start();
    if (mqtt_error != ESP_OK) ESP_LOGE("meter", "MQTT initialization failed: %s", esp_err_to_name(mqtt_error));
    if (network_error == ESP_OK && CONFIG_METER_WIFI_SSID[0]) {
        esp_err_t web_error = meter_web_start();
        if (web_error != ESP_OK) ESP_LOGE("meter", "HTTP initialization failed: %s", esp_err_to_name(web_error));
    }
    ESP_ERROR_CHECK(bench_generator_start());
#if CONFIG_METER_TEST_WIFI_OUTAGE
    bool paused = false, resumed = false;
#endif
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        pulse_counter_snapshot_t pulses;
        meter_snapshot_t state;
        pulse_counter_snapshot(&pulses);
        if (pulses.integrity_fault) meter_state_integrity_fault();
        meter_state_snapshot(&state);
#if CONFIG_METER_TEST_WIFI_OUTAGE
        if (!paused && esp_timer_get_time() >= 180000000) {
            esp_err_t error = device_network_test_pause(true);
            ESP_LOGI("meter", "TEST Wi-Fi pause: %s", esp_err_to_name(error));
            paused = true;
        }
        if (paused && !resumed && esp_timer_get_time() >= 210000000) {
            esp_err_t error = device_network_test_pause(false);
            ESP_LOGI("meter", "TEST Wi-Fi resume: %s", esp_err_to_name(error));
            resumed = true;
        }
#endif
#if CONFIG_METER_SERIAL_DIAGNOSTICS
        ESP_LOGI("meter", "accepted=%" PRIu64 " total=%" PRIu64 " storage=%s overflow=%" PRIu64,
                 pulses.accepted, state.record.pulse_total, state.storage_state, pulses.queue_overflows);
#endif
    }
}
