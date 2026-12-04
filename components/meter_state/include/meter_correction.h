#pragma once

#include "meter_state.h"

#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    uint64_t expected_revision, requested_mwh;
    uint32_t requested_k;
    uint8_t kind;
    char operation_id[METER_EPOCH_BYTES], expected_epoch[METER_EPOCH_BYTES], expected_boot_id[METER_EPOCH_BYTES];
} meter_correction_request_t;
typedef enum {
    METER_CORRECTION_NEW, METER_CORRECTION_REPLAY_PENDING, METER_CORRECTION_REPLAY_COMPLETE, METER_CORRECTION_REPLAY_UNCERTAIN,
    METER_CORRECTION_CONFLICT, METER_CORRECTION_BUSY, METER_CORRECTION_UNAVAILABLE, METER_CORRECTION_INVALID
} meter_correction_decision_t;
meter_correction_decision_t meter_correction_classify(const meter_snapshot_t *state,const meter_correction_request_t *request);
bool meter_correction_make_record(const meter_snapshot_t *state,const meter_correction_request_t *request,
    const char *new_epoch,const char *boot_id,uint64_t cutoff_uptime_us,bool timestamp_valid,uint64_t timestamp_ms,meter_record_t *record);
#ifdef __cplusplus
}
#endif
