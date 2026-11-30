#include "device_network.h"
#include <string.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static device_network_snapshot_t s_state;

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    portENTER_CRITICAL(&s_lock);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) s_state.started = true;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) {
        s_state.started = false;
        s_state.connected = false;
        s_state.connecting = false;
    }
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *event = data;
        s_state.last_disconnect_reason = event->reason;
        s_state.connected = false;
        s_state.connecting = false;
        s_state.last_disconnect_us = esp_timer_get_time();
        s_state.ip[0] = 0;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = data;
        s_state.connected = true;
        s_state.connecting = false;
        s_state.retry_seconds = 1;
        esp_ip4addr_ntoa(&event->ip_info.ip, s_state.ip, sizeof(s_state.ip));
    }
    portEXIT_CRITICAL(&s_lock);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = data;
        ESP_LOGW("network", "Station disconnected, reason=%u", (unsigned)event->reason);
    }
}

static void network_task(void *arg)
{
    int64_t next_attempt_us = 0;
    bool attempted = false;
    unsigned backoff = 1;
    int64_t attempt_started = 0;
    while (true) {
        device_network_snapshot_t snapshot;
        device_network_snapshot(&snapshot);
        int64_t now = esp_timer_get_time();
        if (snapshot.connecting && now - attempt_started > 30000000) {
            esp_wifi_disconnect();
            portENTER_CRITICAL(&s_lock);
            s_state.connecting = false;
            s_state.last_disconnect_us = now;
            if (s_state.errors != UINT64_MAX) ++s_state.errors;
            portEXIT_CRITICAL(&s_lock);
        }
        if (!snapshot.paused && snapshot.started && !snapshot.connected && !snapshot.connecting && now >= next_attempt_us &&
            now >= snapshot.last_disconnect_us + (int64_t)snapshot.retry_seconds * 1000000) {
            portENTER_CRITICAL(&s_lock);
            s_state.connecting = true;
            portEXIT_CRITICAL(&s_lock);
            attempt_started = now;
            esp_err_t error = esp_wifi_connect();
            portENTER_CRITICAL(&s_lock);
            if (attempted && s_state.reconnects != UINT64_MAX) ++s_state.reconnects;
            if (error != ESP_OK) {
                s_state.connecting = false;
                s_state.last_disconnect_us = now;
                if (s_state.errors != UINT64_MAX) ++s_state.errors;
            }
            s_state.retry_seconds = backoff;
            portEXIT_CRITICAL(&s_lock);
            attempted = true;
            next_attempt_us = esp_timer_get_time() + (int64_t)backoff * 1000000;
            if (backoff < 60) backoff = backoff > 30 ? 60 : backoff * 2;
        } else if (snapshot.connected) {
            backoff = 1;
            next_attempt_us = 0;
            wifi_ap_record_t ap;
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                portENTER_CRITICAL(&s_lock);
                s_state.rssi = ap.rssi;
                portEXIT_CRITICAL(&s_lock);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

esp_err_t device_network_start(void)
{
    s_state.configured = CONFIG_METER_WIFI_SSID[0] != 0;
    strlcpy(s_state.ssid, CONFIG_METER_WIFI_SSID, sizeof(s_state.ssid));
    if (!s_state.configured) return ESP_OK;
    esp_err_t error = esp_netif_init();
    if (error != ESP_OK) return error;
    error = esp_event_loop_create_default();
    if (error != ESP_OK) return error;
    if (!esp_netif_create_default_wifi_sta()) return ESP_ERR_NO_MEM;
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    if ((error = esp_wifi_init(&init)) != ESP_OK) return error;
    if ((error = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL)) != ESP_OK) return error;
    if ((error = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL)) != ESP_OK) return error;
    if ((error = esp_wifi_set_storage(WIFI_STORAGE_RAM)) != ESP_OK) return error;
    if ((error = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK) return error;
    wifi_config_t config = {0};
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    if (strlen(CONFIG_METER_WIFI_SSID) > sizeof(config.sta.ssid) || strlen(CONFIG_METER_WIFI_PASSWORD) > sizeof(config.sta.password)) return ESP_ERR_INVALID_SIZE;
    memcpy(config.sta.ssid, CONFIG_METER_WIFI_SSID, strlen(CONFIG_METER_WIFI_SSID));
    memcpy(config.sta.password, CONFIG_METER_WIFI_PASSWORD, strlen(CONFIG_METER_WIFI_PASSWORD));
    if ((error = esp_wifi_set_config(WIFI_IF_STA, &config)) != ESP_OK) return error;
    if ((error = esp_wifi_start()) != ESP_OK) return error;
    if (CONFIG_METER_WIFI_TX_POWER && (error = esp_wifi_set_max_tx_power(CONFIG_METER_WIFI_TX_POWER)) != ESP_OK) return error;
#if CONFIG_METER_TEST_TRACE
    wifi_scan_config_t scan = {.ssid = (uint8_t *)CONFIG_METER_WIFI_SSID, .show_hidden = true};
    if (esp_wifi_scan_start(&scan, true) == ESP_OK) {
        wifi_ap_record_t records[8];
        uint16_t count = 8;
        if (esp_wifi_scan_get_ap_records(&count, records) == ESP_OK) {
            for (unsigned i = 0; i < count; ++i) ESP_LOGI("network", "TEST AP candidate rssi=%d channel=%u authmode=%u", records[i].rssi, (unsigned)records[i].primary, (unsigned)records[i].authmode);
        }
    }
#endif
    if (CONFIG_METER_SNTP_SERVER[0]) {
        esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, CONFIG_METER_SNTP_SERVER);
        esp_sntp_init();
    }
    return xTaskCreate(network_task, "network", 4096, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void device_network_snapshot(device_network_snapshot_t *snapshot)
{
    portENTER_CRITICAL(&s_lock);
    *snapshot = s_state;
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t device_network_test_pause(bool pause)
{
#if CONFIG_METER_TEST_MODE
    portENTER_CRITICAL(&s_lock);
    s_state.paused = pause;
    if (pause) { s_state.connected = false; s_state.connecting = false; }
    portEXIT_CRITICAL(&s_lock);
    return pause ? esp_wifi_stop() : esp_wifi_start();
#else
    (void)pause;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
