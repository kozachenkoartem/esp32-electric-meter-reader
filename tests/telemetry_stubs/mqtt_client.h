#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
typedef const char *esp_event_base_t;
typedef struct { int error_type,connect_return_code,esp_transport_sock_errno,esp_tls_last_esp_err; } esp_mqtt_error_codes_t;
typedef struct { int msg_id; esp_mqtt_error_codes_t *error_handle; } esp_mqtt_event_t;
typedef esp_mqtt_event_t *esp_mqtt_event_handle_t;
typedef void *esp_mqtt_client_handle_t;
typedef struct {
    struct { struct { const char *hostname; int port, transport; } address; } broker;
    struct { const char *client_id, *username; struct { const char *password; } authentication; } credentials;
    struct { int keepalive; struct { const char *topic, *msg; int qos; bool retain; } last_will; } session;
    struct { bool disable_auto_reconnect; int timeout_ms; } network;
    struct { int limit; } outbox;
} esp_mqtt_client_config_t;
enum { MQTT_EVENT_CONNECTED=1, MQTT_EVENT_DISCONNECTED, MQTT_EVENT_ERROR, MQTT_EVENT_PUBLISHED, MQTT_EVENT_DELETED,
       MQTT_TRANSPORT_OVER_TCP=1, ESP_EVENT_ANY_ID=-1, MQTT_ERROR_TYPE_TCP_TRANSPORT=1, MQTT_ERROR_TYPE_CONNECTION_REFUSED=2 };
int esp_mqtt_client_enqueue(esp_mqtt_client_handle_t,const char *,const char *,int,int,bool,bool);
esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t *);
esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t,int,void (*)(void *,esp_event_base_t,int32_t,void *),void *);
esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t);
esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t);
esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t);
int esp_mqtt_client_get_outbox_size(esp_mqtt_client_handle_t);
