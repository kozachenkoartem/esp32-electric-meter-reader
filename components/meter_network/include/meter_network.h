#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    bool configured, connected, connecting, started, paused;
    bool clock_synced, ap_active, intentional_reconnect;
    char ssid[33], ip[16];
    char hostname[64];
    int rssi;
    unsigned last_disconnect_reason;
    uint64_t reconnects, errors;
    uint32_t retry_seconds;
    int64_t last_disconnect_us;
} meter_network_snapshot_t;
esp_err_t meter_network_start(void);
void meter_network_snapshot(meter_network_snapshot_t *snapshot);
typedef void (*meter_network_poll_observer_t)(void);
void meter_network_set_poll_observer(meter_network_poll_observer_t observer);
uint32_t meter_network_hold(void);
void meter_network_release_hold(uint32_t token);
bool meter_network_begin_background(void);
void meter_network_end_background(void);
#ifdef __cplusplus
}
#endif
