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

bool meter_parse_kwh(const char *text, uint64_t *mwh)
{
    const uint64_t scale = 1000000;
    if (!text || !mwh || *text < '0' || *text > '9') return false;
    uint64_t whole = 0;
    while (*text >= '0' && *text <= '9') {
        const unsigned digit = *text++ - '0';
        if (whole > (UINT64_MAX / scale - digit) / 10) return false;
        whole = whole * 10 + digit;
    }
    uint64_t fraction = 0, place = scale;
    if (*text == '.' || *text == ',') {
        ++text;
        if (*text < '0' || *text > '9') return false;
        while (*text >= '0' && *text <= '9') {
            if (place == 1) return false;
            place /= 10;
            fraction += (unsigned)(*text++ - '0') * place;
        }
    }
    if (*text || fraction > UINT64_MAX - whole * scale) return false;
    *mwh = whole * scale + fraction;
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

static bool hex_identifier(const char *id)
{
    if (!memchr(id, 0, METER_EPOCH_BYTES) || strlen(id) != METER_EPOCH_BYTES - 1) return false;
    for (unsigned i = 0; i < METER_EPOCH_BYTES - 1; ++i)
        if (!((id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f'))) return false;
    return true;
}

static bool valid_correction(const meter_record_t *r)
{
    const meter_correction_receipt_t *c = &r->correction;
    static const char zero_epoch[] = "00000000000000000000000000000000";
    const bool commissioning = c->kind == METER_CORRECTION_COMMISSION;
    return c->revision && c->boot_sequence && (c->kind == METER_CORRECTION_READING || c->kind == METER_CORRECTION_FACTOR || commissioning) &&
        c->previous_k >= 1 && c->previous_k <= METER_MAX_IMPULSES_PER_KWH &&
        c->requested_k >= 1 && c->requested_k <= METER_MAX_IMPULSES_PER_KWH &&
        c->requested_k == r->impulses_per_kwh && c->requested_mwh == r->initial_mwh &&
        hex_identifier(r->counter_epoch) && hex_identifier(c->operation_id) &&
        hex_identifier(c->previous_epoch) && hex_identifier(c->origin_boot_id) &&
        strcmp(r->counter_epoch, c->previous_epoch) &&
        (!commissioning || (!c->previous_valid && !c->previous_mwh && c->revision == 1 && !strcmp(c->previous_epoch, zero_epoch))) &&
        (!c->install_unconfirmed || c->pending) &&
        (c->timestamp_valid ? c->timestamp_ms != 0 && c->timestamp_ms <= INT64_MAX : c->timestamp_ms == 0);
}

bool meter_record_valid(const meter_record_t *r)
{
    if (!r || !valid_record(r)) return false;
    if (r->record_version == 0 || r->record_version == METER_RECORD_VERSION_LEGACY) return true;
    return r->record_version == METER_RECORD_VERSION_CORRECTION && valid_correction(r);
}

bool meter_record_encode_sized(const meter_record_t *r, unsigned char *blob, size_t capacity, size_t *written)
{
    if (!blob || !written || !meter_record_valid(r)) return false;
    const unsigned version = r->record_version ? r->record_version : METER_RECORD_VERSION_LEGACY;
    if (version != METER_RECORD_VERSION_LEGACY && version != METER_RECORD_VERSION_CORRECTION) return false;
    const size_t size = version == METER_RECORD_VERSION_LEGACY ? METER_RECORD_BYTES : METER_RECORD_V2_BYTES;
    if (capacity < size || (version == METER_RECORD_VERSION_CORRECTION && !valid_correction(r))) return false;
    memset(blob, 0, size);
    memcpy(blob, version == METER_RECORD_VERSION_LEGACY ? "MTR1" : "MTR2", 4);
    put_u64(blob + 4, version, 4);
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
    if (version == METER_RECORD_VERSION_CORRECTION) {
        const meter_correction_receipt_t *c = &r->correction;
        put_u64(blob + 219, c->revision, 8);
        put_u64(blob + 227, c->previous_mwh, 8);
        put_u64(blob + 235, c->requested_mwh, 8);
        put_u64(blob + 243, c->previous_k, 4);
        put_u64(blob + 247, c->requested_k, 4);
        put_u64(blob + 251, c->cutoff_uptime_us, 8);
        put_u64(blob + 259, c->timestamp_ms, 8);
        memcpy(blob + 267, c->operation_id, METER_EPOCH_BYTES);
        memcpy(blob + 300, c->previous_epoch, METER_EPOCH_BYTES);
        memcpy(blob + 333, c->origin_boot_id, METER_EPOCH_BYTES);
        blob[366] = c->kind;
        blob[367] = c->pending ? 1 : 0;
        blob[368] = c->timestamp_valid ? 1 : 0;
        put_u64(blob + 369, c->boot_sequence, 8);
        blob[377] = c->previous_valid ? 1 : 0;
        blob[378] = c->install_unconfirmed ? 1 : 0;
    }
    put_u64(blob + size - 4, checksum(blob, size - 4), 4);
    *written = size;
    return true;
}

bool meter_record_encode(const meter_record_t *r, unsigned char blob[METER_RECORD_BYTES])
{
    size_t written = 0;
    return meter_record_encode_sized(r, blob, METER_RECORD_BYTES, &written) && written == METER_RECORD_BYTES;
}

bool meter_record_decode(const unsigned char *blob, size_t size, meter_record_t *r)
{
    if (!blob || !r) return false;
    const bool v1 = size == METER_RECORD_BYTES && !memcmp(blob, "MTR1", 4) && get_u64(blob + 4, 4) == 1;
    const bool v2 = size == METER_RECORD_V2_BYTES && !memcmp(blob, "MTR2", 4) && get_u64(blob + 4, 4) == 2;
    if ((!v1 && !v2) || get_u64(blob + size - 4, 4) != checksum(blob, size - 4)) return false;
    *r = (meter_record_t){.impulses_per_kwh = get_u64(blob + 8, 4), .integrity_flags = get_u64(blob + 12, 4),
        .pulse_total = get_u64(blob + 16, 8), .initial_mwh = get_u64(blob + 24, 8),
        .current_mwh = get_u64(blob + 32, 8), .remainder = get_u64(blob + 40, 4), .generation = get_u64(blob + 48, 8)};
    memcpy(r->counter_epoch, blob + 56, sizeof(r->counter_epoch));
    memcpy(r->device_id, blob + 89, sizeof(r->device_id));
    memcpy(r->meter_id, blob + 154, sizeof(r->meter_id));
    r->record_version = v2 ? METER_RECORD_VERSION_CORRECTION : METER_RECORD_VERSION_LEGACY;
    if (v2) {
        meter_correction_receipt_t *c = &r->correction;
        c->revision = get_u64(blob + 219, 8);
        c->previous_mwh = get_u64(blob + 227, 8);
        c->requested_mwh = get_u64(blob + 235, 8);
        c->previous_k = get_u64(blob + 243, 4);
        c->requested_k = get_u64(blob + 247, 4);
        c->cutoff_uptime_us = get_u64(blob + 251, 8);
        c->timestamp_ms = get_u64(blob + 259, 8);
        memcpy(c->operation_id, blob + 267, METER_EPOCH_BYTES);
        memcpy(c->previous_epoch, blob + 300, METER_EPOCH_BYTES);
        memcpy(c->origin_boot_id, blob + 333, METER_EPOCH_BYTES);
        c->kind = blob[366];
        if (blob[367] > 1 || blob[368] > 1 || blob[377] > 1 || blob[378] > 1) return false;
        c->pending = blob[367] != 0;
        c->timestamp_valid = blob[368] != 0;
        c->boot_sequence = get_u64(blob + 369, 8);
        c->previous_valid = blob[377] != 0;
        c->install_unconfirmed = blob[378] != 0;
        for (size_t i = 379; i < METER_RECORD_V2_BYTES - 4; ++i) if (blob[i] != 0) return false;
        if (!valid_correction(r)) return false;
    }
    return meter_record_valid(r);
}
