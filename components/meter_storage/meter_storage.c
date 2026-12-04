#include <string.h>
#include "meter_storage.h"
#include "meter_state.h"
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
typedef enum { FINISH_IDLE, FINISH_WAITING, FINISH_RUNNING, FINISH_DONE } finish_phase_t;
typedef enum { FINISH_APPLY, FINISH_COMPLETE, FINISH_UNCERTAIN } finish_kind_t;
static struct {
    uint32_t generation;
    uint64_t revision;
    char operation_id[METER_EPOCH_BYTES];
    finish_phase_t phase;
    finish_kind_t kind;
    esp_err_t result;
    meter_snapshot_t before;
    meter_record_t candidate;
} s_finish;
static TaskHandle_t s_worker;
// Буферы принадлежат единственной задаче записи и не используются из других задач.
static struct {
    unsigned char read_blob[METER_RECORD_V2_BYTES];
    unsigned char first_blob[METER_RECORD_V2_BYTES];
    unsigned char second_blob[METER_RECORD_V2_BYTES];
    meter_record_t auxiliary_record;
    meter_snapshot_t snapshot;
} s_io;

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
    size_t size = sizeof(s_io.read_blob);
    esp_err_t error = nvs_get_blob(handle, "snapshot", s_io.read_blob, &size);
    if (error != ESP_OK) return error;
    return meter_record_decode(s_io.read_blob, size, record) ? ESP_OK : ESP_ERR_INVALID_CRC;
}

static esp_err_t write_record(nvs_handle_t handle, const meter_record_t *record)
{
    size_t size = 0;
    if (!meter_record_encode_sized(record, s_io.first_blob, sizeof(s_io.first_blob), &size)) return ESP_ERR_INVALID_ARG;
    esp_err_t lock_error = meter_persistence_lock();
    if (lock_error != ESP_OK) return lock_error;
    esp_err_t error = nvs_set_blob(handle, "snapshot", s_io.first_blob, size);
    if (error == ESP_OK) error = nvs_commit(handle);
    if (error == ESP_OK) error = read_record(handle, &s_io.auxiliary_record);
    size_t verified_size = 0;
    if (error == ESP_OK && (!meter_record_encode_sized(&s_io.auxiliary_record, s_io.second_blob, sizeof(s_io.second_blob), &verified_size) ||
        verified_size != size || memcmp(s_io.first_blob, s_io.second_blob, size))) error = ESP_ERR_INVALID_CRC;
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
    meter_snapshot_t *snapshot = &s_io.snapshot;
    meter_state_snapshot(snapshot);
    *written = false;
    if (!snapshot->write_allowed) return ESP_ERR_INVALID_STATE;
    *record = snapshot->record;
    bool changed = record->pulse_total != snapshot->saved_pulses || record->integrity_flags != *saved_integrity;
    if (changed) {
        if (snapshot->saved_generation == UINT64_MAX) {
            meter_state_storage("WRITE_ERROR",ESP_ERR_INVALID_SIZE,false);
            return ESP_ERR_INVALID_SIZE;
        }
        record->generation = snapshot->saved_generation + 1;
        const int64_t started = esp_timer_get_time();
        esp_err_t error = write_record(handle,record);
        if (error != ESP_OK) { meter_state_storage("COMMIT_UNCERTAIN",error,false); return error; }
        meter_state_saved(record,esp_timer_get_time()-started);
        *saved_integrity = record->integrity_flags;
        *written = true;
    } else if (checkpoint) {
        // Даже неизменённый финальный снимок проверяется повторным чтением и CRC.
        esp_err_t error = meter_persistence_lock();
        if (error != ESP_OK) return error;
        error = read_record(handle,&s_io.auxiliary_record);
        meter_persistence_unlock();
        size_t expected_size = 0, actual_size = 0;
        if (error == ESP_OK && (!meter_record_encode_sized(record,s_io.first_blob,sizeof(s_io.first_blob),&expected_size) ||
            !meter_record_encode_sized(&s_io.auxiliary_record,s_io.second_blob,sizeof(s_io.second_blob),&actual_size) ||
            expected_size != actual_size || memcmp(s_io.first_blob,s_io.second_blob,expected_size))) error = ESP_ERR_INVALID_CRC;
        if (error != ESP_OK) { meter_state_storage("COMMIT_UNCERTAIN",error,false); return error; }
        *record = s_io.auxiliary_record;
    }
    return ESP_OK;
}

static void storage_task(void *arg)
{
    const bool configured = (uintptr_t)arg != 0;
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
    bool needs_commission = false;
    bool boot_sequence_written = false;
    int64_t boot_write_start = 0;
    error = read_record(handle, &record);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        if (!meter_state_can_commission()) {
            meter_state_storage("CONFIG_MISMATCH", ESP_ERR_INVALID_STATE, false);
            nvs_close(handle);
            vTaskDelete(NULL);
            return;
        }
        meter_state_storage("UNCOMMISSIONED", ESP_OK, false);
        needs_commission = true;
        error = ESP_OK;
    }
    if (error == ESP_OK && !needs_commission && !configured && record.record_version == METER_RECORD_VERSION_LEGACY) {
        meter_state_storage("CONFIG_MISMATCH", ESP_ERR_INVALID_STATE, false);
        nvs_close(handle);
        vTaskDelete(NULL);
        return;
    }
    if (error == ESP_OK && !needs_commission && record.record_version == METER_RECORD_VERSION_CORRECTION) {
        if (!meter_state_matches_record(&record)) {
            meter_state_storage("CONFIG_MISMATCH", ESP_ERR_INVALID_STATE, false);
            nvs_close(handle);
            vTaskDelete(NULL);
            return;
        }
        if (record.generation == UINT64_MAX || record.correction.boot_sequence == UINT64_MAX) {
            meter_state_storage("WRITE_ERROR", ESP_ERR_INVALID_SIZE, false);
            nvs_close(handle);
            vTaskDelete(NULL);
            return;
        }
        ++record.generation;
        ++record.correction.boot_sequence;
        boot_write_start = esp_timer_get_time();
        error = write_record(handle, &record);
        if (error != ESP_OK) {
            meter_state_storage("COMMIT_UNCERTAIN", error, false);
            nvs_close(handle);
            vTaskDelete(NULL);
            return;
        }
        boot_sequence_written = true;
    }
    if (error != ESP_OK) {
        meter_state_storage(error == ESP_ERR_INVALID_CRC ? "CORRUPT" : "READ_ERROR", error, false);
        nvs_close(handle);
        vTaskDelete(NULL);
        return;
    }
    if (!needs_commission) {
        if (!meter_state_restore(&record)) {
            meter_state_storage("CONFIG_MISMATCH", ESP_ERR_INVALID_STATE, false);
            nvs_close(handle);
            vTaskDelete(NULL);
            return;
        }
        meter_state_storage("READY", ESP_OK, true);
        if (boot_sequence_written) meter_state_saved(&record, esp_timer_get_time() - boot_write_start);
    }
    uint32_t saved_integrity = needs_commission ? 0 : record.integrity_flags;
    int64_t next_save = esp_timer_get_time() + save_period_us();
    while (true) {
        uint32_t request = 0;
        uint32_t finish = 0;
        portENTER_CRITICAL(&s_request_lock);
        if (s_finish.phase == FINISH_WAITING) {
            finish = s_finish.generation;
            s_finish.phase = FINISH_RUNNING;
        }
        if (s_request.phase == REQUEST_CANCELLED) s_request.phase = REQUEST_IDLE;
        if (s_request.phase == REQUEST_WAITING) {
            request = s_request.generation;
            s_request.phase = REQUEST_RUNNING;
        }
        bool sealed = s_request.phase == REQUEST_SEALED;
        portEXIT_CRITICAL(&s_request_lock);
        if (finish) {
            if (s_finish.kind == FINISH_APPLY) {
                if (!meter_state_correction_can_install(&s_finish.before, &s_finish.candidate)) {
                    error = ESP_ERR_INVALID_STATE;
                } else {
                    record = s_finish.candidate;
                    error = write_record(handle, &record);
                    if (error == ESP_OK && !meter_state_install_correction(&s_finish.before, &record)) error = ESP_ERR_INVALID_STATE;
                    if (error == ESP_OK) {
                        needs_commission = false;
                        meter_state_snapshot(&s_io.snapshot);
                        record = s_io.snapshot.record;
                        if (!record.correction.pending || !record.correction.install_unconfirmed ||
                            s_io.snapshot.saved_generation == UINT64_MAX) error = ESP_ERR_INVALID_STATE;
                        else {
                            record.correction.install_unconfirmed = false;
                            record.generation = s_io.snapshot.saved_generation + 1;
                            error = write_record(handle, &record);
                            if (error == ESP_OK && !meter_state_confirm_correction_install(&record)) error = ESP_ERR_INVALID_STATE;
                        }
                    }
                    if (error != ESP_OK) meter_state_storage("COMMIT_UNCERTAIN", error, false);
                    else { saved_integrity = record.integrity_flags;next_save = esp_timer_get_time() + save_period_us(); }
                }
            } else {
                meter_state_snapshot(&s_io.snapshot);
                record = s_io.snapshot.record;
                if (!s_io.snapshot.write_allowed || record.record_version != METER_RECORD_VERSION_CORRECTION ||
                    !record.correction.pending || record.correction.revision != s_finish.revision ||
                    strcmp(record.correction.operation_id, s_finish.operation_id) || s_io.snapshot.saved_generation == UINT64_MAX ||
                    record.correction.install_unconfirmed != (s_finish.kind == FINISH_UNCERTAIN)) {
                    error = ESP_ERR_INVALID_STATE;
                } else {
                    record.correction.pending = false;
                    if (s_finish.kind == FINISH_UNCERTAIN) {
                        record.correction.install_unconfirmed = false;
                        record.integrity_flags |= METER_INTEGRITY_CORRECTION_UNCERTAIN;
                    }
                    record.generation = s_io.snapshot.saved_generation + 1;
                    error = write_record(handle, &record);
                    if (error == ESP_OK && !(s_finish.kind == FINISH_UNCERTAIN ?
                        meter_state_finish_uncertain_correction(&record) : meter_state_finish_correction(&record))) error = ESP_ERR_INVALID_STATE;
                    if (error != ESP_OK) meter_state_storage("COMMIT_UNCERTAIN", error, false);
                    else {
                        saved_integrity = record.integrity_flags;
                        next_save = esp_timer_get_time() + save_period_us();
                    }
                }
            }
            portENTER_CRITICAL(&s_request_lock);
            if (s_finish.generation == finish && s_finish.phase == FINISH_RUNNING) {
                s_finish.result = error;
                s_finish.phase = FINISH_DONE;
            }
            portEXIT_CRITICAL(&s_request_lock);
            continue;
        }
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
        if (!needs_commission && !sealed && now >= next_save) {
            bool written;
            save_snapshot(handle,&saved_integrity,false,&record,&written);
            next_save = esp_timer_get_time() + save_period_us();
            continue;
        }
        uint32_t wait_ms = sealed || needs_commission ? UINT32_MAX : (uint32_t)((next_save-now+999)/1000);
        ulTaskNotifyTake(pdTRUE,sealed || needs_commission ? portMAX_DELAY : pdMS_TO_TICKS(wait_ms));
    }
}

esp_err_t meter_storage_start(bool configured)
{
    // Создаётся один раз задачей запуска; счётчик имеет единственного писателя NVS.
    portENTER_CRITICAL(&s_request_lock);
    memset(&s_request,0,sizeof(s_request));
    memset(&s_finish,0,sizeof(s_finish));
    portEXIT_CRITICAL(&s_request_lock);
    return xTaskCreate(storage_task, "meter_storage", 4096, (void *)(uintptr_t)configured, 3, &s_worker) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t meter_storage_checkpoint_for_restart(uint32_t timeout_ms, meter_record_t *saved, uint32_t *ticket)
{
    if (!saved || !ticket || !timeout_ms) return ESP_ERR_INVALID_ARG;
    *ticket = 0;
    meter_snapshot_t snapshot;
    meter_state_snapshot(&snapshot);
    if (!s_worker || !snapshot.write_allowed) return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_request_lock);
    if (s_request.phase != REQUEST_IDLE || s_finish.phase != FINISH_IDLE || s_request.generation == UINT32_MAX) {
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

static esp_err_t finish_correction(uint64_t revision, const char *operation_id, uint32_t *ticket, bool uncertain)
{
    if (!ticket || !operation_id || !memchr(operation_id, 0, METER_EPOCH_BYTES) ||
        strlen(operation_id) != METER_EPOCH_BYTES - 1) return ESP_ERR_INVALID_ARG;
    *ticket = 0;
    meter_snapshot_t state;
    meter_state_snapshot(&state);
    if (!s_worker || !state.write_allowed || state.record.record_version != METER_RECORD_VERSION_CORRECTION ||
        !state.record.correction.pending || state.record.correction.install_unconfirmed != uncertain || state.record.correction.revision != revision ||
        strcmp(state.record.correction.operation_id, operation_id)) return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_request_lock);
    if (s_request.phase != REQUEST_IDLE || s_finish.phase != FINISH_IDLE || s_finish.generation == UINT32_MAX) {
        portEXIT_CRITICAL(&s_request_lock);
        return ESP_ERR_INVALID_STATE;
    }
    const uint32_t generation = ++s_finish.generation;
    s_finish.revision = revision;
    memcpy(s_finish.operation_id, operation_id, METER_EPOCH_BYTES);
    s_finish.kind = uncertain ? FINISH_UNCERTAIN : FINISH_COMPLETE;
    s_finish.phase = FINISH_WAITING;
    portEXIT_CRITICAL(&s_request_lock);
    *ticket = generation;
    xTaskNotifyGive(s_worker);
    return ESP_OK;
}

esp_err_t meter_storage_finish_correction(uint64_t revision, const char *operation_id, uint32_t *ticket)
{
    return finish_correction(revision,operation_id,ticket,false);
}

esp_err_t meter_storage_finish_uncertain_correction(uint64_t revision, const char *operation_id, uint32_t *ticket)
{
    return finish_correction(revision,operation_id,ticket,true);
}

esp_err_t meter_storage_begin_correction(const meter_snapshot_t *before, const meter_record_t *candidate, uint32_t *ticket)
{
    if (!before || !candidate || !ticket || !meter_state_correction_transition_valid(before, candidate)) return ESP_ERR_INVALID_ARG;
    *ticket = 0;
    if (!s_worker || !meter_state_correction_can_install(before, candidate)) return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_request_lock);
    if (s_request.phase != REQUEST_IDLE || s_finish.phase != FINISH_IDLE || s_finish.generation == UINT32_MAX) {
        portEXIT_CRITICAL(&s_request_lock);
        return ESP_ERR_INVALID_STATE;
    }
    const uint32_t generation = ++s_finish.generation;
    s_finish.before = *before;
    s_finish.candidate = *candidate;
    s_finish.kind = FINISH_APPLY;
    s_finish.phase = FINISH_WAITING;
    portEXIT_CRITICAL(&s_request_lock);
    *ticket = generation;
    xTaskNotifyGive(s_worker);
    return ESP_OK;
}

bool meter_storage_take_correction_result(uint32_t ticket, esp_err_t *result)
{
    if (!ticket || !result) return false;
    bool done = false;
    portENTER_CRITICAL(&s_request_lock);
    if (s_finish.generation == ticket && s_finish.phase == FINISH_DONE) {
        *result = s_finish.result;
        s_finish.phase = FINISH_IDLE;
        done = true;
    }
    portEXIT_CRITICAL(&s_request_lock);
    return done;
}

bool meter_storage_correction_apply_in_flight(void)
{
    portENTER_CRITICAL(&s_request_lock);
    const bool active = s_finish.phase != FINISH_IDLE && s_finish.kind == FINISH_APPLY;
    portEXIT_CRITICAL(&s_request_lock);
    return active;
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
