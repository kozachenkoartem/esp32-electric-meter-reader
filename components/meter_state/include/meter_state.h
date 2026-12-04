#pragma once
#include "meter_math.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif
enum { METER_INTEGRITY_CORRECTION_UNCERTAIN = 1U << 3 };

typedef struct {
    meter_record_t record;
    uint64_t boot_pulses, saved_pulses, saved_generation, save_count, storage_errors;
    uint64_t nvs_erases;
    uint64_t overlapped_erases, generated_during_erases, captured_during_erases;
    int64_t max_erase_duration_us;
    int64_t last_pulse_us, last_interval_us, last_save_us, last_flash_duration_us;
    bool absolute_valid, write_allowed;
    esp_err_t storage_error;
    char storage_state[24];
} meter_snapshot_t;

bool meter_state_init(void);
bool meter_state_can_commission(void);
void meter_state_set_integrity_reader(bool (*reader)(void));
void meter_state_pulse(int64_t timestamp_us);
void meter_state_integrity_fault(void);
bool meter_state_restore(const meter_record_t *record);
bool meter_state_matches_record(const meter_record_t *record);
bool meter_state_correction_transition_valid(const meter_snapshot_t *before, const meter_record_t *committed);
bool meter_state_correction_can_install(const meter_snapshot_t *before, const meter_record_t *committed);
bool meter_state_install_correction(const meter_snapshot_t *before, const meter_record_t *committed);
bool meter_state_confirm_correction_install(const meter_record_t *committed);
bool meter_state_finish_correction(const meter_record_t *committed);
bool meter_state_finish_uncertain_correction(const meter_record_t *committed);
void meter_state_snapshot(meter_snapshot_t *snapshot);
void meter_state_storage(const char *state, esp_err_t error, bool write_allowed);
void meter_state_saved(const meter_record_t *record, int64_t duration_us);
void meter_state_note_erase(int64_t duration_us);
void meter_state_note_flash_overlap(uint64_t generated, uint64_t captured);
#ifdef __cplusplus
}
#endif
