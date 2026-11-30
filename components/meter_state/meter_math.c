#include "meter_math.h"
#include <math.h>
#include <string.h>

bool meter_parse_u64(const char *text, uint64_t *value)
{
    if (!text || !*text) return false;
    uint64_t result = 0;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9') return false;
        unsigned digit = *text - '0';
        if (result > (UINT64_MAX - digit) / 10) return false;
        result = result * 10 + digit;
    }
    *value = result;
    return true;
}

bool meter_energy(uint64_t initial, uint64_t pulses, uint32_t constant, uint64_t *energy, uint32_t *remainder)
{
    const uint64_t scale = 1000000;
    if (!constant || pulses / constant > UINT64_MAX / scale) return false;
    uint64_t whole = pulses / constant * scale;
    uint64_t numerator = (pulses % constant) * scale;
    if (whole > UINT64_MAX - numerator / constant) return false;
    whole += numerator / constant;
    if (initial > UINT64_MAX - whole) return false;
    *energy = initial + whole;
    *remainder = numerator % constant;
    return true;
}

bool meter_power(uint32_t constant, int64_t interval_us, int64_t age_us, double *watts, double *hz)
{
    if (!constant || interval_us <= 0 || age_us < 0) return false;
    int64_t deadline = interval_us > 100000000 ? 300000000 : interval_us * 3;
    if (deadline < 30000000) deadline = 30000000;
    if (age_us > deadline) return false;
    *watts = 3.6e12 / constant / (double)interval_us;
    *hz = 1e6 / (double)interval_us;
    return isfinite(*watts) && isfinite(*hz);
}

static void put_u64(unsigned char *p, uint64_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) { p[i] = value & 255; value >>= 8; }
}

static uint64_t get_u64(const unsigned char *p, unsigned bytes)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) value |= (uint64_t)p[i] << (8 * i);
    return value;
}

static uint32_t checksum(const unsigned char *p, size_t size)
{
    uint32_t crc = UINT32_MAX;
    while (size--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
    }
    return ~crc;
}

static bool valid_record(const meter_record_t *r)
{
    uint64_t energy;
    uint32_t remainder;
    return memchr(r->device_id, 0, sizeof(r->device_id)) && r->device_id[0] &&
           memchr(r->meter_id, 0, sizeof(r->meter_id)) && r->meter_id[0] &&
           memchr(r->counter_epoch, 0, sizeof(r->counter_epoch)) && strlen(r->counter_epoch) == 32 &&
           meter_energy(r->initial_mwh, r->pulse_total, r->impulses_per_kwh, &energy, &remainder) &&
           energy == r->current_mwh && remainder == r->remainder;
}

bool meter_record_encode(const meter_record_t *r, unsigned char blob[METER_RECORD_BYTES])
{
    if (!valid_record(r)) return false;
    memset(blob, 0, METER_RECORD_BYTES);
    memcpy(blob, "MTR1", 4);
    put_u64(blob + 4, 1, 4);
    put_u64(blob + 8, r->impulses_per_kwh, 4);
    put_u64(blob + 12, r->integrity_flags, 4);
    put_u64(blob + 16, r->pulse_total, 8);
    put_u64(blob + 24, r->initial_mwh, 8);
    put_u64(blob + 32, r->current_mwh, 8);
    put_u64(blob + 40, r->remainder, 4);
    put_u64(blob + 48, r->generation, 8);
    memcpy(blob + 56, r->counter_epoch, sizeof(r->counter_epoch));
    memcpy(blob + 89, r->device_id, sizeof(r->device_id));
    memcpy(blob + 154, r->meter_id, sizeof(r->meter_id));
    put_u64(blob + 252, checksum(blob, 252), 4);
    return true;
}

bool meter_record_decode(const unsigned char *blob, size_t size, meter_record_t *r)
{
    if (size != METER_RECORD_BYTES || memcmp(blob, "MTR1", 4) || get_u64(blob + 4, 4) != 1 ||
        get_u64(blob + 252, 4) != checksum(blob, 252)) return false;
    *r = (meter_record_t){.impulses_per_kwh = get_u64(blob + 8, 4), .integrity_flags = get_u64(blob + 12, 4),
        .pulse_total = get_u64(blob + 16, 8), .initial_mwh = get_u64(blob + 24, 8),
        .current_mwh = get_u64(blob + 32, 8), .remainder = get_u64(blob + 40, 4), .generation = get_u64(blob + 48, 8)};
    memcpy(r->counter_epoch, blob + 56, sizeof(r->counter_epoch));
    memcpy(r->device_id, blob + 89, sizeof(r->device_id));
    memcpy(r->meter_id, blob + 154, sizeof(r->meter_id));
    return valid_record(r);
}
