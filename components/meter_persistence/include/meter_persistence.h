#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif
bool meter_persistence_admit(size_t partition_bytes, size_t free_entries, size_t blob_bytes);
esp_err_t meter_persistence_initialize(void);
esp_err_t meter_persistence_lock(void);
void meter_persistence_unlock(void);
esp_err_t meter_persistence_admit_write(size_t blob_bytes);
#ifdef __cplusplus
}
#endif
