#include "meter_state.h"
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static meter_snapshot_t s_state;
static bool (*s_integrity_reader)(void);
static bool s_identity_valid;
static bool s_commission_allowed;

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
    bool unconfigured = CONFIG_METER_INITIAL_MWH[0] == 0;
#if CONFIG_METER_TEST_MODE
#if CONFIG_METER_TEST_UNCOMMISSIONED
    initial = 0;
    valid = false;
    unconfigured = true;
#else
    initial = 0;
    valid = true;
    unconfigured = false;
#endif
#endif
    s_identity_valid = valid_id(CONFIG_METER_DEVICE_ID) && valid_id(CONFIG_METER_ID);
    s_commission_allowed = s_identity_valid && (unconfigured || valid);
    valid = valid && s_identity_valid;
    s_state.record.impulses_per_kwh = CONFIG_METER_IMPULSES_PER_KWH;
    s_state.record.initial_mwh = valid ? initial : 0;
    s_state.record.current_mwh = s_state.record.initial_mwh;
    strlcpy(s_state.record.device_id, CONFIG_METER_DEVICE_ID, sizeof(s_state.record.device_id));
    strlcpy(s_state.record.meter_id, CONFIG_METER_ID, sizeof(s_state.record.meter_id));
    strlcpy(s_state.storage_state, s_identity_valid ? "RESTORING" : "CONFIG_MISMATCH", sizeof(s_state.storage_state));
    return valid;
}

bool meter_state_can_commission(void) { return s_commission_allowed; }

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

bool meter_state_matches_record(const meter_record_t *record)
{
    if (!s_identity_valid || !meter_record_valid(record)) return false;
    portENTER_CRITICAL(&s_lock);
    const bool matches = !strcmp(s_state.record.device_id, record->device_id) && !strcmp(s_state.record.meter_id, record->meter_id) &&
        (record->record_version == METER_RECORD_VERSION_CORRECTION ||
         (s_state.record.initial_mwh == record->initial_mwh && s_state.record.impulses_per_kwh == record->impulses_per_kwh));
    portEXIT_CRITICAL(&s_lock);
    return matches;
}

bool meter_state_restore(const meter_record_t *record)
{
    bool valid = false;
    if (!meter_state_matches_record(record)) return false;
    portENTER_CRITICAL(&s_lock);
    if (record->pulse_total <= UINT64_MAX - s_state.boot_pulses) {
        uint32_t flags = s_state.record.integrity_flags;
        s_state.record = *record;
        s_state.record.pulse_total += s_state.boot_pulses;
        s_state.record.integrity_flags |= flags;
        valid = meter_energy(record->initial_mwh, s_state.record.pulse_total, record->impulses_per_kwh,
                             &s_state.record.current_mwh, &s_state.record.remainder);
        s_state.absolute_valid = valid && !s_state.record.integrity_flags &&
            !(s_state.record.record_version == METER_RECORD_VERSION_CORRECTION && s_state.record.correction.pending);
        s_state.saved_pulses = record->pulse_total;
        s_state.saved_generation = record->generation;
        s_state.write_allowed = valid;
    }
    portEXIT_CRITICAL(&s_lock);
    return valid;
}

bool meter_state_correction_transition_valid(const meter_snapshot_t *before, const meter_record_t *committed)
{
    if (!before || !committed || !s_identity_valid || !meter_record_valid(committed) ||
        committed->record_version != METER_RECORD_VERSION_CORRECTION || !committed->correction.pending || !committed->correction.install_unconfirmed ||
        (before->record.record_version == METER_RECORD_VERSION_CORRECTION && before->record.correction.pending) ||
        before->saved_generation == UINT64_MAX || committed->generation != before->saved_generation + 1 ||
        committed->pulse_total != 0 ||
        committed->correction.previous_k != before->record.impulses_per_kwh ||
        strcmp(committed->device_id, before->record.device_id) || strcmp(committed->meter_id, before->record.meter_id)) return false;
    const bool commissioning = committed->correction.kind == METER_CORRECTION_COMMISSION;
    const uint32_t clearable = committed->correction.kind == METER_CORRECTION_READING ? METER_INTEGRITY_CORRECTION_UNCERTAIN : 0;
    const uint32_t required_flags = before->record.integrity_flags & ~clearable;
    if ((committed->integrity_flags & required_flags) != required_flags) return false;
    if (commissioning) {
        if (before->write_allowed || strcmp(before->storage_state, "UNCOMMISSIONED") || before->absolute_valid) return false;
    } else if (!before->write_allowed || strcmp(before->storage_state, "READY") ||
               committed->correction.previous_mwh != before->record.current_mwh ||
               committed->correction.previous_valid != before->absolute_valid ||
               strcmp(committed->correction.previous_epoch, before->record.counter_epoch)) return false;
    const uint64_t previous_revision = before->record.record_version == METER_RECORD_VERSION_CORRECTION ?
        before->record.correction.revision : 0;
    const uint64_t current_boot_sequence = before->record.record_version == METER_RECORD_VERSION_CORRECTION ?
        before->record.correction.boot_sequence : 1;
    if (previous_revision == UINT64_MAX || committed->correction.revision != previous_revision + 1) return false;
    if (committed->correction.boot_sequence != current_boot_sequence) return false;
    return true;
}

static bool correction_current_matches(const meter_snapshot_t *before)
{
    return s_state.write_allowed == before->write_allowed && !strcmp(s_state.storage_state, before->storage_state) &&
        s_state.saved_generation == before->saved_generation &&
        s_state.record.record_version == before->record.record_version &&
        s_state.record.correction.revision == before->record.correction.revision &&
        s_state.record.pulse_total >= before->record.pulse_total &&
        s_state.record.initial_mwh == before->record.initial_mwh &&
        s_state.record.impulses_per_kwh == before->record.impulses_per_kwh &&
        !strcmp(s_state.record.counter_epoch, before->record.counter_epoch);
}

bool meter_state_correction_can_install(const meter_snapshot_t *before, const meter_record_t *committed)
{
    if (!meter_state_correction_transition_valid(before,committed)) return false;
    portENTER_CRITICAL(&s_lock);
    const bool valid = correction_current_matches(before);
    portEXIT_CRITICAL(&s_lock);
    return valid;
}

bool meter_state_install_correction(const meter_snapshot_t *before, const meter_record_t *committed)
{
    if (!meter_state_correction_transition_valid(before,committed)) return false;
    bool installed = false;
    portENTER_CRITICAL(&s_lock);
    if (correction_current_matches(before)) {
        const uint64_t late_pulses = s_state.record.pulse_total - before->record.pulse_total;
        uint64_t energy;uint32_t remainder;
        if (meter_energy(committed->initial_mwh, late_pulses, committed->impulses_per_kwh, &energy, &remainder)) {
            const uint32_t clearable = committed->correction.kind == METER_CORRECTION_READING ? METER_INTEGRITY_CORRECTION_UNCERTAIN : 0;
            const uint32_t integrity = s_state.record.integrity_flags & ~clearable;
            s_state.record = *committed;
            s_state.record.pulse_total = late_pulses;
            s_state.record.current_mwh = energy;
            s_state.record.remainder = remainder;
            s_state.record.integrity_flags |= integrity;
            s_state.saved_pulses = committed->pulse_total;
            s_state.saved_generation = committed->generation;
            s_state.last_pulse_us = s_state.last_interval_us = 0;
            s_state.last_save_us = esp_timer_get_time();
            s_state.write_allowed = true;
            s_state.storage_error = ESP_OK;
            strlcpy(s_state.storage_state, "READY", sizeof(s_state.storage_state));
            if (s_state.save_count != UINT64_MAX) ++s_state.save_count;
            s_state.absolute_valid = false;
            installed = true;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return installed;
}

static bool same_correction_receipt(const meter_correction_receipt_t *a, const meter_correction_receipt_t *b)
{
    return a->revision == b->revision && a->boot_sequence == b->boot_sequence &&
        a->previous_mwh == b->previous_mwh && a->requested_mwh == b->requested_mwh &&
        a->cutoff_uptime_us == b->cutoff_uptime_us && a->timestamp_ms == b->timestamp_ms &&
        a->previous_k == b->previous_k && a->requested_k == b->requested_k &&
        a->kind == b->kind && a->timestamp_valid == b->timestamp_valid && a->previous_valid == b->previous_valid &&
        !strcmp(a->operation_id,b->operation_id) && !strcmp(a->previous_epoch,b->previous_epoch) &&
        !strcmp(a->origin_boot_id,b->origin_boot_id);
}

typedef enum { MARKER_INSTALL, MARKER_COMPLETE, MARKER_UNCERTAIN } marker_transition_t;
static bool commit_correction_marker(const meter_record_t *committed,marker_transition_t transition)
{
    const bool finish = transition != MARKER_INSTALL;
    const bool expect_unconfirmed = transition != MARKER_COMPLETE;
    if (!meter_record_valid(committed) || committed->record_version != METER_RECORD_VERSION_CORRECTION ||
        committed->correction.install_unconfirmed || committed->correction.pending == finish ||
        (transition == MARKER_UNCERTAIN && !(committed->integrity_flags & METER_INTEGRITY_CORRECTION_UNCERTAIN))) return false;
    const bool capture_fault = s_integrity_reader && s_integrity_reader();
    bool finished = false;
    portENTER_CRITICAL(&s_lock);
    if (s_state.write_allowed && !strcmp(s_state.storage_state,"READY") &&
        s_state.record.record_version == METER_RECORD_VERSION_CORRECTION && s_state.record.correction.pending &&
        s_state.record.correction.install_unconfirmed == expect_unconfirmed &&
        s_state.saved_generation != UINT64_MAX && committed->generation == s_state.saved_generation + 1 &&
        committed->pulse_total >= s_state.saved_pulses && committed->pulse_total <= s_state.record.pulse_total &&
        committed->initial_mwh == s_state.record.initial_mwh && committed->impulses_per_kwh == s_state.record.impulses_per_kwh &&
        !strcmp(committed->counter_epoch,s_state.record.counter_epoch) &&
        !strcmp(committed->device_id,s_state.record.device_id) && !strcmp(committed->meter_id,s_state.record.meter_id) &&
        same_correction_receipt(&committed->correction,&s_state.record.correction)) {
        s_state.record.correction.pending = committed->correction.pending;
        s_state.record.correction.install_unconfirmed = false;
        s_state.record.integrity_flags |= committed->integrity_flags;
        s_state.record.generation = committed->generation;
        if (capture_fault) s_state.record.integrity_flags |= 4;
        s_state.saved_pulses = committed->pulse_total;
        s_state.saved_generation = committed->generation;
        s_state.last_save_us = esp_timer_get_time();
        if (s_state.save_count != UINT64_MAX) ++s_state.save_count;
        s_state.absolute_valid = finish && !s_state.record.integrity_flags;
        finished = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return finished;
}

bool meter_state_confirm_correction_install(const meter_record_t *committed)
{
    return commit_correction_marker(committed,MARKER_INSTALL);
}

bool meter_state_finish_correction(const meter_record_t *committed)
{
    return commit_correction_marker(committed,MARKER_COMPLETE);
}

bool meter_state_finish_uncertain_correction(const meter_record_t *committed)
{
    return commit_correction_marker(committed,MARKER_UNCERTAIN);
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
    if (!write_allowed && error != ESP_OK) s_state.absolute_valid = false;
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
