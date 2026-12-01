#include "meter_persistence.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

static StaticSemaphore_t s_mutex_control;
static SemaphoreHandle_t s_mutex;

esp_err_t meter_persistence_initialize(void)
{
    // Инициализируется задачей запуска до создания пользователей хранилища.
    if (!s_mutex) s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_control);
    return s_mutex ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t meter_persistence_lock(void)
{
    if (!s_mutex) return ESP_ERR_INVALID_STATE;
    return xSemaphoreTake(s_mutex, portMAX_DELAY) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

void meter_persistence_unlock(void)
{
    xSemaphoreGive(s_mutex);
}

esp_err_t meter_persistence_admit_write(size_t blob_bytes)
{
    const esp_partition_t *partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    if (!partition) return ESP_ERR_NOT_FOUND;
    nvs_stats_t stats;
    esp_err_t error = nvs_get_stats("nvs", &stats);
    if (error != ESP_OK) return error;
    return meter_persistence_admit(partition->size, stats.free_entries, blob_bytes) ? ESP_OK : ESP_ERR_NVS_NOT_ENOUGH_SPACE;
}
