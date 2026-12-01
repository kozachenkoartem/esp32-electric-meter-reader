#pragma once
#include "esp_err.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { METER_OTA_CAPTURE=1U<<0, METER_OTA_STORAGE=1U<<1, METER_OTA_AUTH=1U<<2,
       METER_OTA_NETWORK=1U<<3, METER_OTA_WEB=1U<<4 };
esp_err_t meter_ota_initialize(void);
void meter_ota_ready(uint32_t flags);
void meter_ota_fail(void);
void meter_ota_poll(void);
#ifdef __cplusplus
}
#endif
