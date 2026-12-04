#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "meter_math.h"
#include "meter_state.h"
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t meter_storage_initialize(void);
// Вызывается один раз при запуске; checkpoint/cancel допускаются после восстановления.
esp_err_t meter_storage_start(bool configured);
esp_err_t meter_storage_checkpoint_for_restart(uint32_t timeout_ms, meter_record_t *saved, uint32_t *ticket);
void meter_storage_cancel_restart(uint32_t ticket);
// Вызывается после достоверной записи события коррекции в журнал.
esp_err_t meter_storage_finish_correction(uint64_t revision, const char *operation_id, uint32_t *ticket);
esp_err_t meter_storage_finish_uncertain_correction(uint64_t revision, const char *operation_id, uint32_t *ticket);
esp_err_t meter_storage_begin_correction(const meter_snapshot_t *before, const meter_record_t *candidate, uint32_t *ticket);
bool meter_storage_take_correction_result(uint32_t ticket, esp_err_t *result);
bool meter_storage_correction_apply_in_flight(void);
#ifdef __cplusplus
}
#endif
