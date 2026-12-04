#include <assert.h>
#include <setjmp.h>
#include <string.h>
#include "meter_state.h"
#include "meter_storage.h"
#include "nvs.h"
#include "sdkconfig.h"

static jmp_buf stop;
static unsigned char saved[METER_RECORD_BYTES], pending[METER_RECORD_BYTES];
static bool exists, fail_commit, fail_readback;
static unsigned writes, commits, delays, stop_after, on_delay, on_commit;
static esp_err_t read_error;
static int64_t clock_us;
static bool capture_fault;
static bool storage_locked;
static bool capture_fault_reader(void) { return capture_fault; }

int64_t esp_timer_get_time(void) { return clock_us += 100; }
void esp_fill_random(void *buffer, size_t size) { memset(buffer, 7, size); }
esp_err_t nvs_flash_init(void) { return ESP_OK; }
esp_err_t meter_persistence_initialize(void) { return ESP_OK; }
esp_err_t meter_persistence_lock(void) { assert(!storage_locked); storage_locked = true; return ESP_OK; }
void meter_persistence_unlock(void) { assert(storage_locked); storage_locked = false; }
esp_err_t nvs_open(const char *name, unsigned mode, nvs_handle_t *handle) {
    (void)mode;
#ifdef HOST_PRODUCTION
    assert(!strcmp(name, "meter_prod"));
#else
    assert(!strcmp(name, "meter_test"));
#endif
    *handle = 1; return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *size) {
    (void)h; assert(!strcmp(key, "snapshot"));
    if (read_error) return read_error;
    if (fail_readback && commits) return ESP_ERR_INVALID_STATE;
    if (!exists) return ESP_ERR_NVS_NOT_FOUND;
    assert(*size >= sizeof(saved)); *size = sizeof(saved); memcpy(out, saved, sizeof(saved)); return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *data, size_t size) {
    assert(storage_locked);
    (void)h; assert(!strcmp(key, "snapshot") && size == sizeof(pending));
    memcpy(pending, data, size); ++writes; return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) {
    assert(storage_locked);
    (void)h; ++commits;
    for (unsigned i = 0; i < on_commit; ++i) meter_state_pulse(esp_timer_get_time());
    if (fail_commit) return ESP_ERR_INVALID_STATE;
    memcpy(saved, pending, sizeof(saved)); exists = true; return ESP_OK;
}
void nvs_close(nvs_handle_t h) { (void)h; }
void vTaskDelete(void *task) { (void)task; longjmp(stop, 1); }
void vTaskDelay(unsigned ticks) {
    clock_us += (int64_t)ticks * 1000;
#ifdef HOST_PRODUCTION
    assert(ticks == 600000);
#elif defined(HOST_STRESS_EXPIRY)
    assert(ticks == (delays ? 600000 : 1000));
#else
    assert(ticks == 1000);
#endif
    if (++delays == stop_after) longjmp(stop, 1);
#ifdef HOST_STRESS_EXPIRY
    clock_us = 1100000;
#endif
    for (unsigned i = 0; i < on_delay; ++i) meter_state_pulse(esp_timer_get_time());
}
int xTaskCreate(void (*entry)(void *), const char *name, unsigned stack, void *arg, unsigned priority, void *handle) {
    (void)name; (void)stack; (void)priority; if (handle) *(void **)handle = (void *)1; entry(arg); return 1;
}
unsigned ulTaskNotifyTake(int clear, unsigned ticks) { (void)clear; if (ticks == UINT32_MAX) longjmp(stop, 1); vTaskDelay(ticks); return 0; }
void xTaskNotifyGive(void *task) { (void)task; }
static void run(unsigned until_delay) { stop_after = until_delay; if (!setjmp(stop)) meter_storage_start(true); }
static void initialize(bool present) {
    assert(!storage_locked);
    assert(meter_state_init());
    meter_state_set_integrity_reader(capture_fault_reader);
    capture_fault = false;
    exists = present; writes = commits = delays = on_delay = on_commit = 0;
    fail_commit = fail_readback = false; read_error = 0; clock_us = 0;
    if (present) {
        meter_snapshot_t state; meter_state_snapshot(&state);
        meter_record_t record = state.record;
        strcpy(record.counter_epoch, "0123456789abcdef0123456789abcdef");
        record.generation = 7; record.pulse_total = 100;
        assert(meter_energy(record.initial_mwh, record.pulse_total, record.impulses_per_kwh, &record.current_mwh, &record.remainder));
        assert(meter_record_encode(&record, saved));
    }
}
int main(void) {
    meter_snapshot_t state;
    initialize(true);
    meter_state_pulse(1); meter_state_pulse(2); run(1);
    meter_state_snapshot(&state);
    assert(state.absolute_valid && state.record.pulse_total == 102 && state.saved_pulses == 100 && writes == 0);

    initialize(true); read_error = ESP_ERR_INVALID_STATE; run(1);
    meter_state_snapshot(&state);
    assert(!state.absolute_valid && !state.write_allowed && writes == 0);
    assert(!strcmp(state.storage_state, "READ_ERROR"));

    initialize(true); saved[19] ^= 1; run(1);
    meter_state_snapshot(&state); assert(!state.write_allowed && !strcmp(state.storage_state, "CORRUPT") && writes == 0);

    initialize(false); on_commit = 3; run(1);
    meter_state_snapshot(&state);
    assert(!state.absolute_valid && !state.write_allowed && !strcmp(state.storage_state, "UNCOMMISSIONED") && writes == 0);

    initialize(true); on_delay = 3; on_commit = 7; run(2);
    meter_state_snapshot(&state);
    assert(state.record.pulse_total == 110 && state.saved_pulses == 103 && state.save_count == 1);

    initialize(true); on_delay = 3; fail_commit = true; run(2);
    meter_state_snapshot(&state);
    assert(state.record.pulse_total == 103 && state.saved_pulses == 100 && !state.write_allowed);
    assert(!strcmp(state.storage_state, "COMMIT_UNCERTAIN"));

    initialize(true); on_delay = 3; fail_readback = true; run(2);
    meter_state_snapshot(&state);
    assert(state.saved_pulses == 100 && !state.write_allowed);
    fail_readback = false; on_delay = on_commit = delays = 0; clock_us = 0;
    assert(meter_state_init()); meter_state_pulse(1); run(1);
    meter_state_snapshot(&state);
    assert(state.record.pulse_total == 104 && state.saved_pulses == 103);

    initialize(true); meter_state_integrity_fault(); run(2);
    meter_state_snapshot(&state);
    assert(!state.absolute_valid && state.record.integrity_flags && writes == 1);

    initialize(true); capture_fault = true; run(2);
    meter_state_snapshot(&state);
    assert(!state.absolute_valid && state.record.integrity_flags && writes == 1);
    meter_record_t verified;
    assert(meter_record_decode(saved, sizeof(saved), &verified) && verified.integrity_flags);
    return 0;
}
