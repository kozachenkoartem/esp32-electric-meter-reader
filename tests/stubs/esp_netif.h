#pragma once
#include "esp_event.h"
extern const char test_ip_event[];
#define IP_EVENT test_ip_event
#define IP_EVENT_STA_GOT_IP 1
typedef struct { unsigned addr; } esp_ip4_addr_t;
typedef struct { struct { esp_ip4_addr_t ip; } ip_info; } ip_event_got_ip_t;
esp_err_t esp_netif_init(void);
void *esp_netif_create_default_wifi_sta(void);
char *esp_ip4addr_ntoa(const esp_ip4_addr_t *, char *, int);
