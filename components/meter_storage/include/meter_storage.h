#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "meter_math.h"
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t meter_storage_initialize(void);
// Вызывается один раз при запуске; checkpoint/cancel допускаются после восстановления.
esp_err_t meter_storage_start(bool configured);
esp_err_t meter_storage_checkpoint_for_restart(uint32_t timeout_ms, meter_record_t *saved, uint32_t *ticket);
void meter_storage_cancel_restart(uint32_t ticket);
#ifdef __cplusplus
}
#endif
