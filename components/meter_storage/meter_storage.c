#include <string.h>
#include "meter_storage.h"
#include "meter_state.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_METER_TEST_MODE && !defined(HOST_TEST)
#include "esp_partition.h"
#include "bench_generator.h"
#include "pulse_counter.h"
esp_err_t __real_esp_partition_erase_range(const esp_partition_t *partition, size_t offset, size_t size);
// Измеряет штатное стирание NVS в TEST; не инициирует дополнительных операций.
esp_err_t __wrap_esp_partition_erase_range(const esp_partition_t *partition, size_t offset, size_t size)
{
    bench_snapshot_t generated_before = {0}, generated_after;
    pulse_counter_snapshot_t captured_before = {0}, captured_after;
    bool nvs = partition->type == ESP_PARTITION_TYPE_DATA && partition->subtype == ESP_PARTITION_SUBTYPE_DATA_NVS;
    if (nvs) {
        bench_generator_snapshot(&generated_before);
        pulse_counter_snapshot(&captured_before);
    }
    int64_t start = esp_timer_get_time();
    esp_err_t error = __real_esp_partition_erase_range(partition, offset, size);
    if (error == ESP_OK && nvs) {
        meter_state_note_erase(esp_timer_get_time() - start);
        bench_generator_snapshot(&generated_after);
        pulse_counter_snapshot(&captured_after);
        if (generated_before.active && generated_after.generated > generated_before.generated && captured_after.captured_edges > captured_before.captured_edges)
            meter_state_note_flash_overlap(generated_after.generated - generated_before.generated, captured_after.captured_edges - captured_before.captured_edges);
    }
    return error;
}
#endif

static esp_err_t read_record(nvs_handle_t handle, meter_record_t *record)
{
    unsigned char blob[METER_RECORD_BYTES];
    size_t size = sizeof(blob);
    esp_err_t error = nvs_get_blob(handle, "snapshot", blob, &size);
    if (error != ESP_OK) return error;
    return meter_record_decode(blob, size, record) ? ESP_OK : ESP_ERR_INVALID_CRC;
}

static esp_err_t write_record(nvs_handle_t handle, const meter_record_t *record)
{
    unsigned char blob[METER_RECORD_BYTES];
    if (!meter_record_encode(record, blob)) return ESP_ERR_INVALID_ARG;
    esp_err_t error = nvs_set_blob(handle, "snapshot", blob, sizeof(blob));
    if (error == ESP_OK) error = nvs_commit(handle);
    if (error != ESP_OK) return error;
    meter_record_t check;
    error = read_record(handle, &check);
    if (error != ESP_OK) return error;
    unsigned char verified[METER_RECORD_BYTES];
    if (!meter_record_encode(&check, verified) || memcmp(blob, verified, sizeof(blob))) return ESP_ERR_INVALID_CRC;
    return ESP_OK;
}

static void storage_task(void *arg)
{
    (void)arg;
    esp_err_t error = nvs_flash_init();
    nvs_handle_t handle = 0;
#if CONFIG_METER_TEST_MODE
    const char *name = "meter_test";
#else
    const char *name = "meter_prod";
#endif
    if (error == ESP_OK) error = nvs_open(name, NVS_READWRITE, &handle);
    if (error != ESP_OK) {
        meter_state_storage("READ_ERROR", error, false);
        vTaskDelete(NULL);
        return;
    }
    meter_record_t record;
    bool commissioning = false;
    int64_t commissioning_start = 0;
    error = read_record(handle, &record);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        commissioning = true;
        commissioning_start = esp_timer_get_time();
        meter_snapshot_t snapshot;
        meter_state_snapshot(&snapshot);
        record = snapshot.record;
        record.pulse_total = 0;
        record.current_mwh = record.initial_mwh;
        record.remainder = 0;
        record.generation = 1;
        unsigned char random[16];
        esp_fill_random(random, sizeof(random));
        static const char hex[] = "0123456789abcdef";
        for (unsigned i = 0; i < sizeof(random); ++i) {
            record.counter_epoch[i * 2] = hex[random[i] >> 4];
            record.counter_epoch[i * 2 + 1] = hex[random[i] & 15];
        }
        record.counter_epoch[32] = 0;
        meter_state_storage("COMMISSIONING", ESP_OK, false);
        error = write_record(handle, &record);
    }
    if (error != ESP_OK) {
        meter_state_storage(commissioning ? "COMMIT_UNCERTAIN" : error == ESP_ERR_INVALID_CRC ? "CORRUPT" : "READ_ERROR", error, false);
        nvs_close(handle);
        vTaskDelete(NULL);
        return;
    }
    if (!meter_state_restore(&record)) {
        meter_state_storage("CONFIG_MISMATCH", ESP_ERR_INVALID_STATE, false);
        nvs_close(handle);
        vTaskDelete(NULL);
        return;
    }
    meter_state_storage("READY", ESP_OK, true);
    if (commissioning) meter_state_saved(&record, esp_timer_get_time() - commissioning_start);
    uint32_t saved_integrity = record.integrity_flags;
    while (true) {
        unsigned seconds = 600;
#if CONFIG_METER_TEST_MODE
        if (!CONFIG_METER_TEST_STRESS_SECONDS || esp_timer_get_time() < (int64_t)CONFIG_METER_TEST_STRESS_SECONDS * 1000000)
            seconds = CONFIG_METER_TEST_SAVE_SECONDS;
#endif
        vTaskDelay(pdMS_TO_TICKS(seconds * 1000));
        meter_snapshot_t snapshot;
        meter_state_snapshot(&snapshot);
        if (!snapshot.write_allowed || (snapshot.record.pulse_total == snapshot.saved_pulses && snapshot.record.integrity_flags == saved_integrity)) continue;
        record = snapshot.record;
        if (snapshot.saved_generation == UINT64_MAX) {
            meter_state_storage("WRITE_ERROR", ESP_ERR_INVALID_SIZE, false);
            continue;
        }
        record.generation = snapshot.saved_generation + 1;
        int64_t start = esp_timer_get_time();
        error = write_record(handle, &record);
        if (error == ESP_OK) {
            meter_state_saved(&record, esp_timer_get_time() - start);
            saved_integrity = record.integrity_flags;
        } else {
            // Не заменяем неопределённый результат новым снимком до перезапуска/восстановления.
            meter_state_storage("COMMIT_UNCERTAIN", error, false);
        }
    }
}

esp_err_t meter_storage_start(bool configured)
{
    if (!configured) return ESP_ERR_INVALID_ARG;
    return xTaskCreate(storage_task, "meter_storage", 4096, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
