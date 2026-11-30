#include "meter_state.h"
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static meter_snapshot_t s_state;
static bool (*s_integrity_reader)(void);

void meter_state_set_integrity_reader(bool (*reader)(void)) { s_integrity_reader = reader; }

static bool valid_id(const char *id)
{
    size_t length = strlen(id);
    if (!length || length >= METER_ID_BYTES) return false;
    for (; *id; ++id) if (!((*id >= 'a' && *id <= 'z') || (*id >= 'A' && *id <= 'Z') ||
         (*id >= '0' && *id <= '9') || *id == '-' || *id == '_')) return false;
    return true;
}

bool meter_state_init(void)
{
    s_state = (meter_snapshot_t){0};
    uint64_t initial;
    bool valid = meter_parse_u64(CONFIG_METER_INITIAL_MWH, &initial);
#if CONFIG_METER_TEST_MODE
    initial = 0;
    valid = true;
#endif
    valid = valid && valid_id(CONFIG_METER_DEVICE_ID) && valid_id(CONFIG_METER_ID);
    s_state.record.impulses_per_kwh = CONFIG_METER_IMPULSES_PER_KWH;
    s_state.record.initial_mwh = valid ? initial : 0;
    s_state.record.current_mwh = s_state.record.initial_mwh;
    strlcpy(s_state.record.device_id, CONFIG_METER_DEVICE_ID, sizeof(s_state.record.device_id));
    strlcpy(s_state.record.meter_id, CONFIG_METER_ID, sizeof(s_state.record.meter_id));
    strlcpy(s_state.storage_state, valid ? "RESTORING" : "CONFIG_MISMATCH", sizeof(s_state.storage_state));
    return valid;
}

void meter_state_pulse(int64_t timestamp_us)
{
    portENTER_CRITICAL(&s_lock);
    if (s_state.boot_pulses == UINT64_MAX || s_state.record.pulse_total == UINT64_MAX) {
        s_state.record.integrity_flags |= 1;
        s_state.absolute_valid = false;
    } else {
        ++s_state.boot_pulses;
        ++s_state.record.pulse_total;
        if (!meter_energy(s_state.record.initial_mwh, s_state.record.pulse_total,
                          s_state.record.impulses_per_kwh, &s_state.record.current_mwh, &s_state.record.remainder)) {
            s_state.record.integrity_flags |= 2;
            s_state.absolute_valid = false;
        }
    }
    if (s_state.last_pulse_us && timestamp_us > s_state.last_pulse_us) s_state.last_interval_us = timestamp_us - s_state.last_pulse_us;
    s_state.last_pulse_us = timestamp_us;
    portEXIT_CRITICAL(&s_lock);
}

void meter_state_integrity_fault(void)
{
    portENTER_CRITICAL(&s_lock);
    s_state.record.integrity_flags |= 4;
    s_state.absolute_valid = false;
    portEXIT_CRITICAL(&s_lock);
}

bool meter_state_restore(const meter_record_t *record)
{
    bool valid = false;
    portENTER_CRITICAL(&s_lock);
    if (!strcmp(s_state.record.device_id, record->device_id) && !strcmp(s_state.record.meter_id, record->meter_id) &&
        s_state.record.initial_mwh == record->initial_mwh && s_state.record.impulses_per_kwh == record->impulses_per_kwh &&
        record->pulse_total <= UINT64_MAX - s_state.boot_pulses) {
        uint32_t flags = s_state.record.integrity_flags;
        s_state.record = *record;
        s_state.record.pulse_total += s_state.boot_pulses;
        s_state.record.integrity_flags |= flags;
        valid = meter_energy(record->initial_mwh, s_state.record.pulse_total, record->impulses_per_kwh,
                             &s_state.record.current_mwh, &s_state.record.remainder);
        s_state.absolute_valid = valid && !s_state.record.integrity_flags;
        s_state.saved_pulses = record->pulse_total;
        s_state.saved_generation = record->generation;
        s_state.write_allowed = valid;
    }
    portEXIT_CRITICAL(&s_lock);
    return valid;
}

void meter_state_snapshot(meter_snapshot_t *snapshot)
{
    // Ошибка захвата не должна зависеть от периодического лога или HTTP-запроса.
    bool fault = s_integrity_reader && s_integrity_reader();
    portENTER_CRITICAL(&s_lock);
    if (fault) {
        s_state.record.integrity_flags |= 4;
        s_state.absolute_valid = false;
    }
    *snapshot = s_state;
    portEXIT_CRITICAL(&s_lock);
}

void meter_state_storage(const char *state, esp_err_t error, bool write_allowed)
{
    portENTER_CRITICAL(&s_lock);
    strlcpy(s_state.storage_state, state, sizeof(s_state.storage_state));
    s_state.storage_error = error;
    s_state.write_allowed = write_allowed;
    if (error != ESP_OK && s_state.storage_errors != UINT64_MAX) ++s_state.storage_errors;
    portEXIT_CRITICAL(&s_lock);
}

void meter_state_saved(const meter_record_t *record, int64_t duration_us)
{
    portENTER_CRITICAL(&s_lock);
    s_state.saved_pulses = record->pulse_total;
    s_state.saved_generation = record->generation;
    s_state.record.generation = record->generation;
    s_state.last_save_us = esp_timer_get_time();
    s_state.last_flash_duration_us = duration_us;
    if (s_state.save_count != UINT64_MAX) ++s_state.save_count;
    strlcpy(s_state.storage_state, "READY", sizeof(s_state.storage_state));
    s_state.storage_error = ESP_OK;
    portEXIT_CRITICAL(&s_lock);
}

void meter_state_note_erase(int64_t duration_us)
{
    portENTER_CRITICAL(&s_lock);
    if (s_state.nvs_erases != UINT64_MAX) ++s_state.nvs_erases;
    if (duration_us > s_state.max_erase_duration_us) s_state.max_erase_duration_us = duration_us;
    portEXIT_CRITICAL(&s_lock);
}

void meter_state_note_flash_overlap(uint64_t generated, uint64_t captured)
{
    portENTER_CRITICAL(&s_lock);
    if (s_state.overlapped_erases != UINT64_MAX) ++s_state.overlapped_erases;
    s_state.generated_during_erases = generated > UINT64_MAX - s_state.generated_during_erases ? UINT64_MAX : s_state.generated_during_erases + generated;
    s_state.captured_during_erases = captured > UINT64_MAX - s_state.captured_during_erases ? UINT64_MAX : s_state.captured_during_erases + captured;
    portEXIT_CRITICAL(&s_lock);
}
