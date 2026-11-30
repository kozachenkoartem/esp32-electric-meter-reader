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
    return 0;
}
