#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { METER_WIFI_PS_NONE, METER_WIFI_PS_MIN_MODEM, METER_WIFI_PS_MAX_MODEM };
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
    bool power_save_known, power_save_error;
    int power_save;
    uint64_t raw_events, queued_events, queue_overflows, discarded_events, processed_events;
    uint64_t raw_disconnects, processed_disconnects, link_losses, other_disconnects;
    uint64_t disconnect_boundaries, ignored_disconnects;
    uint64_t connect_calls, connect_failures, configuration_failures;
    uint64_t initial_connections, ip_reconnections, ip_updates;
    uint64_t reason_4, reason_200, reason_2, reason_8, reason_other;
    uint64_t last_connected_ms, last_disconnected_ms;
    bool last_connected_known, last_disconnected_known;
    uint64_t lost_ip_events, lost_ip_query_errors, lost_ip_reconciliations;
    bool lost_ip_reconcile_pending;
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
