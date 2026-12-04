#include <assert.h>
#include <math.h>
#include <string.h>
#include "meter_math.h"

int main(void)
{
    uint64_t value, energy;
    uint32_t remainder;
    double watts, hz;
    assert(meter_parse_u64("18446744073709551615", &value) && value == UINT64_MAX);
    assert(!meter_parse_u64("18446744073709551616", &value));
    assert(!meter_parse_u64("-1", &value));
    assert(!meter_parse_u64("1.5", &value));
    assert(meter_parse_kwh("0", &value) && value == 0);
    assert(meter_parse_kwh("12567.5", &value) && value == 12567500000ULL);
    assert(meter_parse_kwh("0.000001", &value) && value == 1);
    assert(meter_parse_kwh("18446744073709.551615", &value) && value == UINT64_MAX);
    assert(!meter_parse_kwh("18446744073709.551616", &value));
    assert(!meter_parse_kwh("18446744073710", &value));
    assert(!meter_parse_kwh("-1", &value));
    assert(!meter_parse_kwh("1.0000001", &value));
    assert(!meter_parse_kwh("1.", &value));
    assert(!meter_parse_kwh(".1", &value));
    assert(meter_parse_kwh("1,2", &value) && value == 1200000);
    assert(!meter_parse_kwh("1,2.3", &value));
    assert(!meter_parse_kwh(" 1", &value));
    assert(!meter_parse_kwh("1e2", &value));
    assert(meter_energy(12500123000ULL, 1, 1600, &energy, &remainder));
    assert(energy == 12500123625ULL && remainder == 0);
    assert(meter_energy(0, 3, 3, &energy, &remainder));
    assert(energy == 1000000 && remainder == 0);
    assert(meter_energy(0, 1, 3, &energy, &remainder));
    assert(energy == 333333 && remainder == 1);
    assert(!meter_energy(UINT64_MAX, 1, 1600, &energy, &remainder));
    assert(!meter_energy(0, UINT64_MAX, 1, &energy, &remainder));
    assert(!meter_energy(0, 1, 0, &energy, &remainder));
    assert(meter_power(1600, 1000000, 1000000, &watts, &hz));
    assert(fabs(watts - 2250) < 0.001 && fabs(hz - 1) < 0.001);
    assert(meter_power(1600, 50000, 50000, &watts, &hz));
    assert(fabs(watts - 45000) < 0.001 && fabs(hz - 20) < 0.001);
    assert(!meter_power(1600, 1000000, 30000001, &watts, &hz));
    assert(!meter_power(1600, 0, 0, &watts, &hz));
    assert(!meter_power(1600, INT64_MAX, INT64_MAX, &watts, &hz));

    meter_record_t record = {.impulses_per_kwh = 1600, .pulse_total = 123,
        .initial_mwh = 12500123000ULL, .generation = 7};
    strcpy(record.device_id, "test-reader");
    strcpy(record.meter_id, "test-meter");
    strcpy(record.counter_epoch, "0123456789abcdef0123456789abcdef");
    assert(meter_energy(record.initial_mwh, record.pulse_total, record.impulses_per_kwh,
                        &record.current_mwh, &record.remainder));
    unsigned char blob[METER_RECORD_BYTES];
    meter_record_t restored;
    assert(meter_record_encode(&record, blob));
    assert(meter_record_decode(blob, sizeof(blob), &restored));
    assert(restored.pulse_total == record.pulse_total && restored.current_mwh == record.current_mwh);
    assert(!strcmp(restored.counter_epoch, record.counter_epoch));
    blob[19] ^= 1;
    assert(!meter_record_decode(blob, sizeof(blob), &restored));
    assert(!meter_record_decode(blob, 1, &restored));
    record.current_mwh++;
    assert(!meter_record_encode(&record, blob));

    record.current_mwh--;
    record.record_version = METER_RECORD_VERSION_CORRECTION;
    record.correction.revision = 1;
    record.correction.boot_sequence = UINT64_MAX;
    record.correction.previous_mwh = 12500123001ULL;
    record.correction.requested_mwh = record.initial_mwh;
    record.correction.previous_k = 1000;
    record.correction.requested_k = record.impulses_per_kwh;
    record.correction.kind = METER_CORRECTION_READING;
    record.correction.pending = true;
    record.correction.install_unconfirmed = true;
    record.correction.previous_valid = true;
    record.correction.cutoff_uptime_us = 123456;
    strcpy(record.correction.operation_id, "11111111111111111111111111111111");
    strcpy(record.correction.previous_epoch, "22222222222222222222222222222222");
    strcpy(record.correction.origin_boot_id, "33333333333333333333333333333333");
    unsigned char new_blob[METER_RECORD_V2_BYTES];
    size_t written = 0;
    assert(!meter_record_encode(&record, blob));
    assert(meter_record_encode_sized(&record, new_blob, sizeof(new_blob), &written));
    assert(written == METER_RECORD_V2_BYTES && !memcmp(new_blob, "MTR2", 4));
    assert(meter_record_decode(new_blob, written, &restored));
    assert(restored.record_version == METER_RECORD_VERSION_CORRECTION && restored.correction.pending && restored.correction.previous_valid);
    assert(restored.correction.install_unconfirmed);
    assert(restored.correction.revision == 1 && restored.correction.previous_mwh == 12500123001ULL);
    assert(restored.correction.boot_sequence == UINT64_MAX);
    assert(restored.correction.requested_mwh == record.initial_mwh && restored.correction.previous_k == 1000);
    assert(!strcmp(restored.correction.operation_id, record.correction.operation_id));
    assert(!strcmp(restored.correction.previous_epoch, record.correction.previous_epoch));
    assert(!strcmp(restored.correction.origin_boot_id, record.correction.origin_boot_id));
    assert(!meter_record_decode(new_blob, METER_RECORD_BYTES, &restored));
    new_blob[300] ^= 1;
    assert(!meter_record_decode(new_blob, sizeof(new_blob), &restored));
    record.correction.operation_id[0] = 'z';
    assert(!meter_record_encode_sized(&record, new_blob, sizeof(new_blob), &written));
    record.correction.operation_id[0] = '1';
    record.correction.pending = false;
    assert(!meter_record_encode_sized(&record, new_blob, sizeof(new_blob), &written));
    record.correction.install_unconfirmed = false;
    record.correction.timestamp_valid = true;
    record.correction.timestamp_ms = INT64_MAX;
    memset(record.device_id, 'd', METER_ID_BYTES - 1); record.device_id[METER_ID_BYTES - 1] = 0;
    memset(record.meter_id, 'm', METER_ID_BYTES - 1); record.meter_id[METER_ID_BYTES - 1] = 0;
    assert(meter_record_encode_sized(&record, new_blob, sizeof(new_blob), &written));
    assert(meter_record_decode(new_blob, written, &restored));
    assert(!restored.correction.pending && restored.correction.timestamp_valid && restored.correction.timestamp_ms == INT64_MAX);
    assert(!strcmp(record.device_id, restored.device_id) && !strcmp(record.meter_id, restored.meter_id));
    record.correction.timestamp_ms = UINT64_MAX;
    assert(!meter_record_encode_sized(&record, new_blob, sizeof(new_blob), &written));
    record.correction.timestamp_valid = false;record.correction.timestamp_ms = 0;
    record.correction.kind = METER_CORRECTION_COMMISSION;
    record.correction.previous_valid = false;record.correction.previous_mwh = 0;
    strcpy(record.correction.previous_epoch, "00000000000000000000000000000000");
    assert(meter_record_encode_sized(&record, new_blob, sizeof(new_blob), &written));
    assert(meter_record_decode(new_blob, written, &restored) && !restored.correction.previous_valid);
    return 0;
}
