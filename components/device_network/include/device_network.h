#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct {
    bool configured, connected, connecting, started, paused;
    char ssid[33], ip[16];
    int rssi;
    unsigned last_disconnect_reason;
    uint64_t reconnects, errors;
    uint32_t retry_seconds;
    int64_t last_disconnect_us;
} device_network_snapshot_t;
esp_err_t device_network_start(void);
void device_network_snapshot(device_network_snapshot_t *snapshot);
esp_err_t device_network_test_pause(bool pause);
