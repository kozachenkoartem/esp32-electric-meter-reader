#include <inttypes.h>
#include "bench_generator.h"
#include "meter_state.h"
#include "meter_storage.h"
#include "pulse_counter.h"
#include "meter_network.h"
#include "meter_status.h"
#include "meter_telemetry.h"
#include "meter_web.h"
#include "meter_management.h"
#include "meter_ota.h"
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
    ESP_ERROR_CHECK(pulse_counter_start(accepted_pulse));
    esp_err_t ota_error = meter_ota_initialize();
    if (ota_error != ESP_OK) ESP_LOGE("meter", "OTA coordination unavailable: %s", esp_err_to_name(ota_error));
    meter_ota_ready(METER_OTA_CAPTURE);
    esp_err_t entropy_error = meter_management_initialize_entropy();
    if (entropy_error != ESP_OK) { meter_ota_fail(); ESP_LOGE("meter", "Secure random initialization failed"); }
    meter_status_init();
    esp_err_t storage_error = meter_storage_initialize();
    if (storage_error != ESP_OK) { meter_ota_fail(); ESP_LOGE("meter", "NVS initialization failed: %s", esp_err_to_name(storage_error)); }
    if (configured) ESP_ERROR_CHECK(meter_storage_start(true));
    esp_err_t network_error = entropy_error == ESP_OK ? meter_network_start() : entropy_error;
    if (network_error != ESP_OK) ESP_LOGE("meter", "Network initialization failed: %s", esp_err_to_name(network_error));
    if (network_error == ESP_OK) meter_ota_ready(METER_OTA_NETWORK);
    else meter_ota_fail();
    esp_err_t mqtt_error = meter_telemetry_start();
    if (mqtt_error != ESP_OK) ESP_LOGE("meter", "MQTT initialization failed: %s", esp_err_to_name(mqtt_error));
    if (network_error == ESP_OK) {
        esp_err_t web_error = meter_management_start();
        if (web_error != ESP_OK) ESP_LOGE("meter", "HTTP initialization failed: %s", esp_err_to_name(web_error));
    }
    ESP_ERROR_CHECK(bench_generator_start());
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        pulse_counter_snapshot_t pulses;
        meter_snapshot_t state;
        pulse_counter_snapshot(&pulses);
        if (pulses.integrity_fault) meter_state_integrity_fault();
        meter_state_snapshot(&state);
#if CONFIG_METER_SERIAL_DIAGNOSTICS
        ESP_LOGI("meter", "accepted=%" PRIu64 " total=%" PRIu64 " storage=%s overflow=%" PRIu64,
                 pulses.accepted, state.record.pulse_total, state.storage_state, pulses.queue_overflows);
#endif
    }
}
