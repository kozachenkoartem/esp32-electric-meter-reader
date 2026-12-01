#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { METER_RECORD_BYTES = 256, METER_ID_BYTES = 65, METER_EPOCH_BYTES = 33 };
typedef struct {
    uint64_t pulse_total, initial_mwh, current_mwh, generation;
    uint32_t impulses_per_kwh, remainder, integrity_flags;
    char counter_epoch[METER_EPOCH_BYTES];
    char device_id[METER_ID_BYTES];
    char meter_id[METER_ID_BYTES];
} meter_record_t;

bool meter_parse_u64(const char *text, uint64_t *value);
bool meter_energy(uint64_t initial, uint64_t pulses, uint32_t constant, uint64_t *energy, uint32_t *remainder);
bool meter_power(uint32_t constant, int64_t interval_us, int64_t age_us, double *watts, double *hz);
bool meter_record_encode(const meter_record_t *record, unsigned char blob[METER_RECORD_BYTES]);
bool meter_record_decode(const unsigned char *blob, size_t size, meter_record_t *record);
#ifdef __cplusplus
}
#endif
