#pragma once
#include "esp_err.h"
typedef void* esp_task_wdt_user_handle_t;
typedef struct { unsigned timeout_ms,idle_core_mask;bool trigger_panic; } esp_task_wdt_config_t;
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_task_wdt_reconfigure(const esp_task_wdt_config_t*);
esp_err_t esp_task_wdt_add_user(const char*,esp_task_wdt_user_handle_t*);
esp_err_t esp_task_wdt_reset_user(esp_task_wdt_user_handle_t);
esp_err_t esp_task_wdt_delete_user(esp_task_wdt_user_handle_t);
#ifdef __cplusplus
}
#endif
