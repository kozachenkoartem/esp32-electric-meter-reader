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
#include "meter_persistence.h"

typedef enum { REQUEST_IDLE, REQUEST_WAITING, REQUEST_RUNNING, REQUEST_SEALED,
               REQUEST_FAILED, REQUEST_CANCELLED } request_phase_t;
static portMUX_TYPE s_request_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    uint32_t generation;
    request_phase_t phase;
    esp_err_t error;
    meter_record_t record;
} s_request;
static TaskHandle_t s_worker;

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
    esp_err_t lock_error = meter_persistence_lock();
    if (lock_error != ESP_OK) return lock_error;
    esp_err_t error = nvs_set_blob(handle, "snapshot", blob, sizeof(blob));
    if (error == ESP_OK) error = nvs_commit(handle);
    meter_record_t check;
    if (error == ESP_OK) error = read_record(handle, &check);
    unsigned char verified[METER_RECORD_BYTES];
    if (error == ESP_OK && (!meter_record_encode(&check, verified) || memcmp(blob, verified, sizeof(blob)))) error = ESP_ERR_INVALID_CRC;
    meter_persistence_unlock();
    return error;
}

esp_err_t meter_storage_initialize(void)
{
    esp_err_t error = meter_persistence_initialize();
    return error == ESP_OK ? nvs_flash_init() : error;
}

static int64_t save_period_us(void)
{
    unsigned seconds = 600;
#if CONFIG_METER_TEST_MODE
    if (!CONFIG_METER_TEST_STRESS_SECONDS || esp_timer_get_time() < (int64_t)CONFIG_METER_TEST_STRESS_SECONDS * 1000000)
        seconds = CONFIG_METER_TEST_SAVE_SECONDS;
#endif
    return (int64_t)seconds * 1000000;
}

static esp_err_t save_snapshot(nvs_handle_t handle, uint32_t *saved_integrity, bool checkpoint,
                               meter_record_t *record, bool *written)
{
    meter_snapshot_t snapshot;
    meter_state_snapshot(&snapshot);
    *written = false;
    if (!snapshot.write_allowed) return ESP_ERR_INVALID_STATE;
    *record = snapshot.record;
    bool changed = record->pulse_total != snapshot.saved_pulses || record->integrity_flags != *saved_integrity;
    if (changed) {
        if (snapshot.saved_generation == UINT64_MAX) {
            meter_state_storage("WRITE_ERROR",ESP_ERR_INVALID_SIZE,false);
            return ESP_ERR_INVALID_SIZE;
        }
        record->generation = snapshot.saved_generation + 1;
        const int64_t started = esp_timer_get_time();
        esp_err_t error = write_record(handle,record);
        if (error != ESP_OK) { meter_state_storage("COMMIT_UNCERTAIN",error,false); return error; }
        meter_state_saved(record,esp_timer_get_time()-started);
        *saved_integrity = record->integrity_flags;
        *written = true;
    } else if (checkpoint) {
        // Даже неизменённый финальный снимок проверяется повторным чтением и CRC.
        meter_record_t durable;
        esp_err_t error = meter_persistence_lock();
        if (error != ESP_OK) return error;
        error = read_record(handle,&durable);
        meter_persistence_unlock();
        unsigned char expected[METER_RECORD_BYTES], actual[METER_RECORD_BYTES];
        if (error == ESP_OK && (!meter_record_encode(record,expected) ||
            !meter_record_encode(&durable,actual) || memcmp(expected,actual,sizeof(expected)))) error = ESP_ERR_INVALID_CRC;
        if (error != ESP_OK) { meter_state_storage("COMMIT_UNCERTAIN",error,false); return error; }
        *record = durable;
    }
    return ESP_OK;
}

static void storage_task(void *arg)
{
    (void)arg;
    esp_err_t error = meter_storage_initialize();
    nvs_handle_t handle = 0;
#if CONFIG_METER_TEST_MODE
    const char *name = "meter_test";
#else
    const char *name = "meter_prod";
#endif
    if (error == ESP_OK) {
        error = meter_persistence_lock();
        if (error == ESP_OK) {
            error = nvs_open(name, NVS_READWRITE, &handle);
            meter_persistence_unlock();
        }
    }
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
    int64_t next_save = esp_timer_get_time() + save_period_us();
    while (true) {
        uint32_t request = 0;
        portENTER_CRITICAL(&s_request_lock);
        if (s_request.phase == REQUEST_CANCELLED) s_request.phase = REQUEST_IDLE;
        if (s_request.phase == REQUEST_WAITING) {
            request = s_request.generation;
            s_request.phase = REQUEST_RUNNING;
        }
        bool sealed = s_request.phase == REQUEST_SEALED;
        portEXIT_CRITICAL(&s_request_lock);
        if (request) {
            bool written;
            error = save_snapshot(handle,&saved_integrity,true,&record,&written);
            if (written) next_save = esp_timer_get_time() + save_period_us();
            portENTER_CRITICAL(&s_request_lock);
            if (s_request.generation == request && s_request.phase == REQUEST_RUNNING) {
                s_request.error = error;
                s_request.record = record;
                s_request.phase = error == ESP_OK ? REQUEST_SEALED : REQUEST_FAILED;
            } else if (s_request.generation == request && s_request.phase == REQUEST_CANCELLED) {
                s_request.phase = REQUEST_IDLE;
            }
            portEXIT_CRITICAL(&s_request_lock);
            continue;
        }
        int64_t now = esp_timer_get_time();
        if (!sealed && now >= next_save) {
            bool written;
            save_snapshot(handle,&saved_integrity,false,&record,&written);
            next_save = esp_timer_get_time() + save_period_us();
            continue;
        }
        uint32_t wait_ms = sealed ? UINT32_MAX : (uint32_t)((next_save-now+999)/1000);
        ulTaskNotifyTake(pdTRUE,sealed ? portMAX_DELAY : pdMS_TO_TICKS(wait_ms));
    }
}

esp_err_t meter_storage_start(bool configured)
{
    if (!configured) return ESP_ERR_INVALID_ARG;
    // Создаётся один раз задачей запуска; счётчик имеет единственного писателя NVS.
    portENTER_CRITICAL(&s_request_lock);
    memset(&s_request,0,sizeof(s_request));
    portEXIT_CRITICAL(&s_request_lock);
    return xTaskCreate(storage_task, "meter_storage", 4096, NULL, 3, &s_worker) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t meter_storage_checkpoint_for_restart(uint32_t timeout_ms, meter_record_t *saved, uint32_t *ticket)
{
    if (!saved || !ticket || !timeout_ms) return ESP_ERR_INVALID_ARG;
    *ticket = 0;
    meter_snapshot_t snapshot;
    meter_state_snapshot(&snapshot);
    if (!s_worker || !snapshot.write_allowed) return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_request_lock);
    if (s_request.phase != REQUEST_IDLE || s_request.generation == UINT32_MAX) {
        portEXIT_CRITICAL(&s_request_lock);
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t generation = ++s_request.generation;
    s_request.phase = REQUEST_WAITING;
    portEXIT_CRITICAL(&s_request_lock);
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    xTaskNotifyGive(s_worker);
    for (;;) {
        int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s_request_lock);
        if (now >= deadline) {
            if (s_request.generation == generation) {
                s_request.phase = s_request.phase == REQUEST_RUNNING ? REQUEST_CANCELLED : REQUEST_IDLE;
            }
            portEXIT_CRITICAL(&s_request_lock);
            xTaskNotifyGive(s_worker);
            return ESP_ERR_TIMEOUT;
        }
        if (s_request.generation == generation && s_request.phase == REQUEST_SEALED) {
            *saved = s_request.record;
            *ticket = generation;
            portEXIT_CRITICAL(&s_request_lock);
            return ESP_OK;
        }
        if (s_request.generation == generation && s_request.phase == REQUEST_FAILED) {
            esp_err_t error = s_request.error;
            s_request.phase = REQUEST_IDLE;
            portEXIT_CRITICAL(&s_request_lock);
            return error;
        }
        portEXIT_CRITICAL(&s_request_lock);
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void meter_storage_cancel_restart(uint32_t ticket)
{
    bool notify = false;
    portENTER_CRITICAL(&s_request_lock);
    if (ticket && s_request.generation == ticket) {
        s_request.phase = s_request.phase == REQUEST_RUNNING ? REQUEST_CANCELLED : REQUEST_IDLE;
        notify = true;
    }
    portEXIT_CRITICAL(&s_request_lock);
    if (notify && s_worker) xTaskNotifyGive(s_worker);
}
