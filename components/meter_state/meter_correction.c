#include "meter_correction.h"
#include <string.h>

static bool identifier(const char id[METER_EPOCH_BYTES])
{
    if (!id) return false;
    for (unsigned i=0;i<METER_EPOCH_BYTES-1;++i)
        if (!((id[i]>='0'&&id[i]<='9')||(id[i]>='a'&&id[i]<='f'))) return false;
    return id[METER_EPOCH_BYTES-1] == 0;
}

bool meter_correction_make_record(const meter_snapshot_t *state,const meter_correction_request_t *request,
    const char *new_epoch,const char *boot_id,uint64_t cutoff_uptime_us,bool timestamp_valid,uint64_t timestamp_ms,meter_record_t *record)
{
    static const char zero_epoch[]="00000000000000000000000000000000";
    if (!record || meter_correction_classify(state,request) != METER_CORRECTION_NEW ||
        !identifier(new_epoch) || !identifier(boot_id) || strcmp(request->expected_boot_id,boot_id) || state->saved_generation == UINT64_MAX) return false;
    const bool commissioning=request->kind==METER_CORRECTION_COMMISSION;
    const uint64_t previous_revision=state->record.record_version==METER_RECORD_VERSION_CORRECTION ? state->record.correction.revision : 0;
    if (previous_revision==UINT64_MAX) return false;
    *record=state->record;
    if(request->kind==METER_CORRECTION_READING)record->integrity_flags&=~METER_INTEGRITY_CORRECTION_UNCERTAIN;
    record->record_version=METER_RECORD_VERSION_CORRECTION;
    record->generation=state->saved_generation+1;
    record->pulse_total=0;record->remainder=0;
    record->initial_mwh=request->kind==METER_CORRECTION_FACTOR ? state->record.current_mwh : request->requested_mwh;
    record->current_mwh=record->initial_mwh;
    record->impulses_per_kwh=request->requested_k;
    memcpy(record->counter_epoch,new_epoch,METER_EPOCH_BYTES);
    memset(&record->correction,0,sizeof(record->correction));
    meter_correction_receipt_t *receipt=&record->correction;
    receipt->revision=previous_revision+1;
    receipt->boot_sequence=state->record.record_version==METER_RECORD_VERSION_CORRECTION ? state->record.correction.boot_sequence : 1;
    receipt->previous_mwh=commissioning ? 0 : state->record.current_mwh;
    receipt->previous_valid=!commissioning&&state->absolute_valid;
    receipt->requested_mwh=record->initial_mwh;
    receipt->previous_k=state->record.impulses_per_kwh;
    receipt->requested_k=request->requested_k;
    receipt->cutoff_uptime_us=cutoff_uptime_us;
    receipt->timestamp_valid=timestamp_valid;receipt->timestamp_ms=timestamp_ms;
    receipt->kind=request->kind;receipt->pending=true;receipt->install_unconfirmed=true;
    memcpy(receipt->operation_id,request->operation_id,METER_EPOCH_BYTES);
    memcpy(receipt->previous_epoch,commissioning ? zero_epoch : state->record.counter_epoch,METER_EPOCH_BYTES);
    memcpy(receipt->origin_boot_id,boot_id,METER_EPOCH_BYTES);
    return meter_record_valid(record);
}

meter_correction_decision_t meter_correction_classify(const meter_snapshot_t *state,const meter_correction_request_t *request)
{
    if (!state || !request || !identifier(request->operation_id) || !identifier(request->expected_boot_id) ||
        (request->kind != METER_CORRECTION_READING && request->kind != METER_CORRECTION_FACTOR &&
         request->kind != METER_CORRECTION_COMMISSION) || !request->requested_k ||
        request->requested_k > METER_MAX_IMPULSES_PER_KWH ||
        (request->kind == METER_CORRECTION_FACTOR && request->requested_mwh != 0)) return METER_CORRECTION_INVALID;
    const bool commissioning = request->kind == METER_CORRECTION_COMMISSION;
    if (commissioning ? request->expected_epoch[0] != 0 : !identifier(request->expected_epoch)) return METER_CORRECTION_INVALID;
    const bool corrected = state->record.record_version == METER_RECORD_VERSION_CORRECTION;
    if (corrected && !meter_record_valid(&state->record)) return METER_CORRECTION_UNAVAILABLE;
    if (corrected && !strcmp(state->record.correction.operation_id,request->operation_id)) {
        const meter_correction_receipt_t *receipt=&state->record.correction;
        if (receipt->revision == 0 || request->expected_revision != receipt->revision-1 ||
            request->kind != receipt->kind || request->requested_k != receipt->requested_k ||
            strcmp(request->expected_boot_id,receipt->origin_boot_id) ||
            (request->kind != METER_CORRECTION_FACTOR && request->requested_mwh != receipt->requested_mwh) ||
            (!commissioning && strcmp(request->expected_epoch,receipt->previous_epoch))) return METER_CORRECTION_CONFLICT;
        if (receipt->pending) return METER_CORRECTION_REPLAY_PENDING;
        return state->record.integrity_flags & METER_INTEGRITY_CORRECTION_UNCERTAIN ?
            METER_CORRECTION_REPLAY_UNCERTAIN : METER_CORRECTION_REPLAY_COMPLETE;
    }
    if (corrected && state->record.correction.pending) return METER_CORRECTION_BUSY;
    if (commissioning) {
        if (state->write_allowed || strcmp(state->storage_state,"UNCOMMISSIONED")) return METER_CORRECTION_UNAVAILABLE;
        return request->expected_revision == 0 ? METER_CORRECTION_NEW : METER_CORRECTION_CONFLICT;
    }
    if (!state->write_allowed || strcmp(state->storage_state,"READY") || !meter_record_valid(&state->record) ||
        (request->kind == METER_CORRECTION_FACTOR && !state->absolute_valid)) return METER_CORRECTION_UNAVAILABLE;
    const uint64_t revision=corrected ? state->record.correction.revision : 0;
    if (revision == UINT64_MAX || request->expected_revision != revision ||
        strcmp(request->expected_epoch,state->record.counter_epoch)) return METER_CORRECTION_CONFLICT;
    return METER_CORRECTION_NEW;
}
