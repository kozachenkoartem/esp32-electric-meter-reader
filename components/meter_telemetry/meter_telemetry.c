#include "meter_telemetry.h"
#include "meter_status.h"
#include "meter_network.h"
#include "device_diagnostics.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "mqtt_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

enum { kPending = 8, kEventCapacity = 32, kPayloadBytes = 4096, kOutboxBytes = 8192, kTaskStackBytes = 8192,
       kConnectionTimeoutUs = 30000000, kEnqueueStallUs = 30000000, kEnqueueStallCount = 3,
       kStableConnectionUs = 60000000, kRetryMaxSeconds = 60, kTopicPrefixMaxBytes = 64 };
typedef struct { int id, message_id; uintptr_t generation; } mqtt_notice_t;
typedef struct { int message_id; int64_t since_us; bool used; } pending_t;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static meter_transport_snapshot_t s_stats;
static QueueHandle_t s_notices;
static bool s_recreate, s_announce;
static bool s_connected_once;
static bool s_generation_connected;
static uintptr_t s_event_generation;
static unsigned s_enqueue_failures;
static int64_t s_first_enqueue_failure_us;
static char s_payload[kPayloadBytes];
static pending_t s_pending[kPending];

static void snapshot(meter_transport_snapshot_t *result)
{
    portENTER_CRITICAL(&s_lock);
    *result = s_stats;
    portEXIT_CRITICAL(&s_lock);
}

static void mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t event = data;
    uintptr_t generation = (uintptr_t)arg;
    portENTER_CRITICAL(&s_lock);
    if (!generation || generation != s_event_generation) { portEXIT_CRITICAL(&s_lock); return; }
    if (id == MQTT_EVENT_CONNECTED) {
        if (!s_stats.connected && s_connected_once && s_stats.reconnects != UINT64_MAX) ++s_stats.reconnects;
        if (!s_stats.connected) {
            if (s_stats.connect_events != UINT64_MAX) ++s_stats.connect_events;
            s_stats.last_connected_us = esp_timer_get_time();
        }
        s_connected_once = true;
        s_generation_connected = true;
        s_stats.connected = true; s_announce = true;
    }
    if (id == MQTT_EVENT_DISCONNECTED) {
        if (s_stats.disconnect_events != UINT64_MAX) ++s_stats.disconnect_events;
        s_stats.last_disconnected_us = esp_timer_get_time();
        s_stats.connected = false; s_recreate = true;
    }
    if (id == MQTT_EVENT_ERROR) {
        if (s_stats.errors != UINT64_MAX) ++s_stats.errors;
        if (s_stats.mqtt_error_events != UINT64_MAX) ++s_stats.mqtt_error_events;
        if (event && event->error_handle) {
            const esp_mqtt_error_codes_t *error=event->error_handle;
            s_stats.last_error_known = true;
            s_stats.last_error_type = error->error_type;
            s_stats.last_error_code = error->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED ? error->connect_return_code :
                error->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT ? (error->esp_transport_sock_errno ? error->esp_transport_sock_errno : error->esp_tls_last_esp_err) : 0;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    if (id == MQTT_EVENT_PUBLISHED || id == MQTT_EVENT_DELETED) {
        const mqtt_notice_t notice = {.id = id, .message_id = event->msg_id, .generation = generation};
        if (xQueueSend(s_notices, &notice, 0) != pdPASS) {
            portENTER_CRITICAL(&s_lock);
            if (s_stats.notice_overflows != UINT64_MAX) ++s_stats.notice_overflows;
            portEXIT_CRITICAL(&s_lock);
        }
    }
}

static bool enqueue(esp_mqtt_client_handle_t client, const char *topic, const char *payload, bool retain)
{
    unsigned slot = 0;
    while (slot < kPending && s_pending[slot].used) ++slot;
    int id = slot < kPending ? esp_mqtt_client_enqueue(client, topic, payload, 0, 1, retain, true) : -1;
    portENTER_CRITICAL(&s_lock);
    if (id < 0) {
        if (s_stats.errors != UINT64_MAX) ++s_stats.errors;
        if (s_stats.enqueue_errors != UINT64_MAX) ++s_stats.enqueue_errors;
        if (id == -2 && s_stats.outbox_full != UINT64_MAX) ++s_stats.outbox_full;
        if (!s_enqueue_failures) s_first_enqueue_failure_us = esp_timer_get_time();
        if (s_enqueue_failures < kEnqueueStallCount) ++s_enqueue_failures;
    } else {
        s_enqueue_failures = 0;
        s_pending[slot] = (pending_t){.message_id = id, .since_us = esp_timer_get_time(), .used = true};
        ++s_stats.pending;
        if (s_stats.enqueued != UINT64_MAX) ++s_stats.enqueued;
        s_stats.last_publish_us = esp_timer_get_time();
    }
    portEXIT_CRITICAL(&s_lock);
    return id >= 0;
}

static void telemetry_task(void *arg)
{
    char root[144], availability[168], state_topic[168], power_topic[168], heartbeat_topic[168], client_id[112], will[320];
    snprintf(root, sizeof(root), "%s/%s", meter_topic_prefix(), CONFIG_METER_DEVICE_ID);
    snprintf(availability, sizeof(availability), "%s/availability", root);
    snprintf(state_topic, sizeof(state_topic), "%s/state", root);
    snprintf(power_topic, sizeof(power_topic), "%s/power", root);
    snprintf(heartbeat_topic, sizeof(heartbeat_topic), "%s/heartbeat", root);
    snprintf(client_id, sizeof(client_id), "meter-%s-%s", meter_mode(), CONFIG_METER_DEVICE_ID);
    esp_mqtt_client_handle_t client = NULL;
    uint64_t sequence = 0, connection = 0, heartbeat_sequence = 0;
    device_diagnostics_schedule_t heartbeat_schedule = {0};
    int64_t retry_us = 0, next_state_us = 0, next_power_us = 0;
    int64_t connection_started_us = 0;
    int64_t next_outbox_us = 0;
    bool client_started = false, teardown_fault = false;
    unsigned retry_seconds = 1;
    int64_t state_period = 60000000, power_period = 10000000;
#if CONFIG_METER_TEST_MODE
    if (CONFIG_METER_TEST_TELEMETRY_MS) state_period = power_period = (int64_t)CONFIG_METER_TEST_TELEMETRY_MS * 1000;
#endif
    while (true) {
        mqtt_notice_t notice;
        while (xQueueReceive(s_notices, &notice, 0) == pdPASS) {
            if (notice.generation != (uintptr_t)connection) continue;
            for (unsigned i = 0; i < kPending; ++i) {
                if (s_pending[i].used && s_pending[i].message_id == notice.message_id) {
                    s_pending[i].used = false;
                    portENTER_CRITICAL(&s_lock);
                    if (s_stats.pending) --s_stats.pending;
                    if (notice.id == MQTT_EVENT_PUBLISHED) {
                        if (s_stats.acknowledgements != UINT64_MAX) ++s_stats.acknowledgements;
                        s_stats.last_ack_us = esp_timer_get_time();
                    } else if (s_stats.dropped != UINT64_MAX) ++s_stats.dropped;
                    portEXIT_CRITICAL(&s_lock);
                    break;
                }
            }
        }
        meter_network_snapshot_t network;
        meter_network_snapshot(&network);
        bool recreate, announce;
        portENTER_CRITICAL(&s_lock);
        recreate = s_recreate || !network.connected;
        announce = s_announce;
        s_announce = false;
        portEXIT_CRITICAL(&s_lock);
        int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s_lock);
        if (s_stats.connected && s_connected_once && now >= s_stats.last_connected_us &&
            now-s_stats.last_connected_us >= kStableConnectionUs) retry_seconds = 1;
        portEXIT_CRITICAL(&s_lock);
        if (teardown_fault) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
        if (client && client_started && !recreate && now - connection_started_us >= kConnectionTimeoutUs) {
            portENTER_CRITICAL(&s_lock);
            if (!s_generation_connected && !s_recreate && s_event_generation) {
                s_event_generation = 0;
                if (s_stats.connection_timeouts != UINT64_MAX) ++s_stats.connection_timeouts;
                recreate = true;
            }
            portEXIT_CRITICAL(&s_lock);
        }
        portENTER_CRITICAL(&s_lock);
        if (client && s_enqueue_failures >= kEnqueueStallCount && !s_stats.pending &&
            now - s_first_enqueue_failure_us >= kEnqueueStallUs) {
            if (s_stats.enqueue_stalls != UINT64_MAX) ++s_stats.enqueue_stalls;
            s_enqueue_failures = 0;
            recreate = true;
        }
        portEXIT_CRITICAL(&s_lock);
#if CONFIG_METER_TEST_MODE
        if (CONFIG_METER_TEST_STRESS_SECONDS && now >= (int64_t)CONFIG_METER_TEST_STRESS_SECONDS * 1000000) {
            state_period = 60000000;
            power_period = 10000000;
        }
#endif
        for (unsigned i = 0; i < kPending; ++i) if (s_pending[i].used && now - s_pending[i].since_us > 30000000) {
            recreate = true;
            portENTER_CRITICAL(&s_lock);
            if (s_stats.ack_timeouts != UINT64_MAX) ++s_stats.ack_timeouts;
            portEXIT_CRITICAL(&s_lock);
            break;
        }
        if (client && recreate) {
            portENTER_CRITICAL(&s_lock);
            s_event_generation = 0;
            portEXIT_CRITICAL(&s_lock);
            esp_err_t cleanup = client_started ? esp_mqtt_client_stop(client) : ESP_OK;
            if (cleanup == ESP_OK) cleanup = esp_mqtt_client_destroy(client);
            if (cleanup != ESP_OK) {
                portENTER_CRITICAL(&s_lock);
                s_stats.connected = false;
                if (s_stats.teardown_errors != UINT64_MAX) ++s_stats.teardown_errors;
                portEXIT_CRITICAL(&s_lock);
                teardown_fault = true;
                continue;
            }
            client = NULL;
            client_started = false;
            xQueueReset(s_notices);
            memset(s_pending, 0, sizeof(s_pending));
            portENTER_CRITICAL(&s_lock);
            s_stats.connected = false;
            s_stats.outbox_known = false;
            s_stats.dropped = s_stats.pending > UINT64_MAX - s_stats.dropped ? UINT64_MAX : s_stats.dropped + s_stats.pending;
            s_stats.pending = 0;
            s_enqueue_failures = 0;
            s_recreate = s_announce = false;
            portEXIT_CRITICAL(&s_lock);
            retry_us = now + (int64_t)retry_seconds * 1000000;
            if (retry_seconds < kRetryMaxSeconds) retry_seconds = retry_seconds > kRetryMaxSeconds/2 ? kRetryMaxSeconds : retry_seconds * 2;
        }
        if (!client && network.connected && now >= retry_us) {
            if (connection >= UINTPTR_MAX) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
            ++connection;
            snprintf(will, sizeof(will), "{\"schema_version\":1,\"device_id\":\"%s\",\"mode\":\"%s\",\"boot_id\":\"%s\",\"connection_seq\":\"%" PRIu64 "\",\"status\":\"offline\"}",
                     CONFIG_METER_DEVICE_ID, meter_mode(), meter_boot_id(), connection);
            portENTER_CRITICAL(&s_lock);
            s_recreate = s_announce = false;
            s_generation_connected = false;
            s_event_generation = (uintptr_t)connection;
            portEXIT_CRITICAL(&s_lock);
            esp_mqtt_client_config_t config = {
                .broker.address = {.hostname = CONFIG_METER_MQTT_HOST, .port = CONFIG_METER_MQTT_PORT, .transport = MQTT_TRANSPORT_OVER_TCP},
                .credentials = {.client_id = client_id, .username = CONFIG_METER_MQTT_USERNAME, .authentication.password = CONFIG_METER_MQTT_PASSWORD},
                .session = {.keepalive = 20, .last_will = {.topic = availability, .msg = will, .qos = 1, .retain = true}},
                .network = {.disable_auto_reconnect = true, .timeout_ms = 2000},
                .outbox.limit = kOutboxBytes,
            };
            client = esp_mqtt_client_init(&config);
            esp_err_t error = client ? esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event, (void *)(uintptr_t)connection) : ESP_ERR_NO_MEM;
            if (error == ESP_OK) {
                error = esp_mqtt_client_start(client);
                if (error == ESP_OK) { client_started = true; connection_started_us = esp_timer_get_time(); }
            }
            if (error != ESP_OK) {
                portENTER_CRITICAL(&s_lock);
                s_event_generation = 0;
                s_stats.connected = false;
                s_announce = false;
                if (s_stats.errors != UINT64_MAX) ++s_stats.errors;
                if (s_stats.start_errors != UINT64_MAX) ++s_stats.start_errors;
                portEXIT_CRITICAL(&s_lock);
                if (client && esp_mqtt_client_destroy(client) != ESP_OK) {
                    portENTER_CRITICAL(&s_lock);
                    if (s_stats.teardown_errors != UINT64_MAX) ++s_stats.teardown_errors;
                    portEXIT_CRITICAL(&s_lock);
                    teardown_fault = true;
                    continue;
                }
                client = NULL;
                retry_us = now + (int64_t)retry_seconds * 1000000;
                if (retry_seconds < kRetryMaxSeconds) retry_seconds = retry_seconds > kRetryMaxSeconds/2 ? kRetryMaxSeconds : retry_seconds * 2;
            }
        }
        if (client && announce) {
            if (connection == UINT64_MAX || sequence > UINT64_MAX - 4) {
                portENTER_CRITICAL(&s_lock); s_recreate = true; portEXIT_CRITICAL(&s_lock);
            } else {
                portENTER_CRITICAL(&s_lock); s_stats.connection_seq = connection; portEXIT_CRITICAL(&s_lock);
                snprintf(s_payload, sizeof(s_payload), "{\"schema_version\":1,\"device_id\":\"%s\",\"mode\":\"%s\",\"boot_id\":\"%s\",\"connection_seq\":\"%" PRIu64 "\",\"status\":\"online\"}",
                         CONFIG_METER_DEVICE_ID, meter_mode(), meter_boot_id(), connection);
                enqueue(client, availability, s_payload, true);
                next_state_us = next_power_us = 0;
            }
        }
        meter_transport_snapshot_t transport;
        if (client && client_started && now >= next_outbox_us) {
            const int size=esp_mqtt_client_get_outbox_size(client);
            portENTER_CRITICAL(&s_lock);
            s_stats.outbox_known=size>=0;
            if (size>=0) s_stats.outbox_bytes=size;
            portEXIT_CRITICAL(&s_lock);
            next_outbox_us=now+1000000;
        }
        snapshot(&transport);
        bool heartbeat_due = device_diagnostics_due(&heartbeat_schedule,client && transport.connected,now/1000);
        if (client && transport.connected && connection && sequence < UINT64_MAX - 2) {
            if (now >= next_state_us) {
                if (meter_status_json("state", connection, ++sequence, s_payload, sizeof(s_payload))) enqueue(client, state_topic, s_payload, true);
                next_state_us = now + state_period;
            }
            if (now >= next_power_us) {
                if (meter_status_json("power", connection, ++sequence, s_payload, sizeof(s_payload))) enqueue(client, power_topic, s_payload, false);
                next_power_us = now + power_period;
            }
            if (heartbeat_due && heartbeat_sequence < UINT64_MAX) {
                if (meter_diagnostics_json(connection,++heartbeat_sequence,s_payload,sizeof(s_payload)))
                    enqueue(client,heartbeat_topic,s_payload,false);
                else {
                    portENTER_CRITICAL(&s_lock);
                    if (s_stats.serialization_errors != UINT64_MAX) ++s_stats.serialization_errors;
                    portEXIT_CRITICAL(&s_lock);
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

esp_err_t meter_telemetry_start(void)
{
    s_stats.configured = CONFIG_METER_MQTT_HOST[0] && CONFIG_METER_MQTT_USERNAME[0] && CONFIG_METER_MQTT_PASSWORD[0];
    meter_status_transport(snapshot);
    if (!s_stats.configured) return ESP_OK;
    const char *prefix = meter_topic_prefix();
    size_t length = strlen(prefix);
    if (!length || length > kTopicPrefixMaxBytes || prefix[0] == '/' || prefix[length - 1] == '/' ||
        strpbrk(prefix, "+#")) return ESP_ERR_INVALID_ARG;
    s_notices = xQueueCreate(kEventCapacity, sizeof(mqtt_notice_t));
    if (!s_notices) return ESP_ERR_NO_MEM;
    return xTaskCreate(telemetry_task, "telemetry", kTaskStackBytes, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
