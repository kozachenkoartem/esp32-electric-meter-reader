#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_event.h"
extern const char test_wifi_event[];
#define WIFI_EVENT test_wifi_event
#define WIFI_EVENT_STA_START 1
#define WIFI_EVENT_STA_STOP 2
#define WIFI_EVENT_STA_DISCONNECTED 3
#define WIFI_STORAGE_RAM 0
#define WIFI_MODE_STA 0
#define WIFI_IF_STA 0
#define WIFI_ALL_CHANNEL_SCAN 1
#define WIFI_CONNECT_AP_BY_SIGNAL 0
#define WIFI_AUTH_WPA2_PSK 3
typedef struct { unsigned reason; } wifi_event_sta_disconnected_t;
typedef struct { bool nvs_enable; } wifi_init_config_t;
#define WIFI_INIT_CONFIG_DEFAULT() ((wifi_init_config_t){.nvs_enable=true})
typedef struct { struct { uint8_t ssid[32], password[64]; int scan_method, sort_method; struct {int authmode;} threshold; } sta; } wifi_config_t;
typedef struct { int rssi; } wifi_ap_record_t;
esp_err_t esp_wifi_init(const wifi_init_config_t *);
esp_err_t esp_wifi_set_storage(int);
esp_err_t esp_wifi_set_mode(int);
esp_err_t esp_wifi_set_config(int,const wifi_config_t *);
esp_err_t esp_wifi_start(void);
esp_err_t esp_wifi_stop(void);
esp_err_t esp_wifi_connect(void);
esp_err_t esp_wifi_disconnect(void);
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *);
esp_err_t esp_wifi_set_max_tx_power(int);
