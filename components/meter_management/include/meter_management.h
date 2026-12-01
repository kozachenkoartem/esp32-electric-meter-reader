#pragma once
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t meter_management_initialize_entropy(void);
esp_err_t meter_management_start(void);
#ifdef __cplusplus
}
#endif
