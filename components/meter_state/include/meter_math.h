#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { METER_RECORD_BYTES = 256, METER_RECORD_V2_BYTES = 512, METER_ID_BYTES = 65, METER_EPOCH_BYTES = 33 };
enum { METER_RECORD_VERSION_LEGACY = 1, METER_RECORD_VERSION_CORRECTION = 2,
       METER_CORRECTION_READING = 1, METER_CORRECTION_FACTOR = 2, METER_CORRECTION_COMMISSION = 3,
       METER_MAX_IMPULSES_PER_KWH = 1000000 };
typedef struct {
    uint64_t revision, boot_sequence, previous_mwh, requested_mwh, cutoff_uptime_us, timestamp_ms;
    uint32_t previous_k, requested_k;
    char operation_id[METER_EPOCH_BYTES], previous_epoch[METER_EPOCH_BYTES], origin_boot_id[METER_EPOCH_BYTES];
    uint8_t kind;
    bool pending, timestamp_valid, previous_valid, install_unconfirmed;
} meter_correction_receipt_t;
typedef struct {
    uint64_t pulse_total, initial_mwh, current_mwh, generation;
    uint32_t impulses_per_kwh, remainder, integrity_flags;
    char counter_epoch[METER_EPOCH_BYTES];
    char device_id[METER_ID_BYTES];
    char meter_id[METER_ID_BYTES];
    uint8_t record_version;
    meter_correction_receipt_t correction;
} meter_record_t;

bool meter_parse_u64(const char *text, uint64_t *value);
bool meter_parse_kwh(const char *text, uint64_t *mwh);
bool meter_energy(uint64_t initial, uint64_t pulses, uint32_t constant, uint64_t *energy, uint32_t *remainder);
bool meter_power(uint32_t constant, int64_t interval_us, int64_t age_us, double *watts, double *hz);
bool meter_record_valid(const meter_record_t *record);
bool meter_record_encode(const meter_record_t *record, unsigned char blob[METER_RECORD_BYTES]);
bool meter_record_encode_sized(const meter_record_t *record, unsigned char *blob, size_t capacity, size_t *written);
bool meter_record_decode(const unsigned char *blob, size_t size, meter_record_t *record);
#ifdef __cplusplus
}
#endif
