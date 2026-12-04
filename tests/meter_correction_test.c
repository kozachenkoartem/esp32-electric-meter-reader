#include "meter_correction.h"
#include <assert.h>
#include <string.h>

int main(void)
{
    meter_snapshot_t state={0};
    state.write_allowed=true;state.absolute_valid=true;strcpy(state.storage_state,"READY");
    state.record.impulses_per_kwh=1600;state.record.initial_mwh=1000;
    state.record.current_mwh=1000;
    strcpy(state.record.device_id,"meter");strcpy(state.record.meter_id,"main");
    strcpy(state.record.counter_epoch,"11111111111111111111111111111111");
    meter_correction_request_t request={0};
    request.kind=METER_CORRECTION_READING;request.requested_mwh=2000;request.requested_k=1600;
    strcpy(request.operation_id,"22222222222222222222222222222222");
    strcpy(request.expected_epoch,state.record.counter_epoch);
    strcpy(request.expected_boot_id,"44444444444444444444444444444444");
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_NEW);
    meter_record_t candidate;
    assert(meter_correction_make_record(&state,&request,"33333333333333333333333333333333",
        "44444444444444444444444444444444",1234,false,0,&candidate));
    assert(meter_record_valid(&candidate)&&candidate.correction.pending&&candidate.correction.revision==1);
    assert(candidate.pulse_total==0&&candidate.initial_mwh==2000&&candidate.current_mwh==2000);
    assert(candidate.correction.previous_mwh==1000&&candidate.correction.previous_valid);
    assert(!strcmp(candidate.correction.previous_epoch,state.record.counter_epoch));
    request.expected_revision=1;
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_CONFLICT);
    request.expected_revision=0;

    state.record.record_version=METER_RECORD_VERSION_CORRECTION;
    state.record.initial_mwh=state.record.current_mwh=2000;
    strcpy(state.record.counter_epoch,"33333333333333333333333333333333");
    state.record.correction.revision=1;state.record.correction.boot_sequence=1;
    state.record.correction.previous_mwh=1000;state.record.correction.previous_valid=true;
    state.record.correction.requested_mwh=2000;state.record.correction.previous_k=1600;state.record.correction.requested_k=1600;
    state.record.correction.kind=METER_CORRECTION_READING;state.record.correction.pending=true;
    strcpy(state.record.correction.operation_id,request.operation_id);
    strcpy(state.record.correction.previous_epoch,request.expected_epoch);
    strcpy(state.record.correction.origin_boot_id,"44444444444444444444444444444444");
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_REPLAY_PENDING);
    request.requested_mwh=2001;
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_CONFLICT);
    request.requested_mwh=2000;
    request.operation_id[0]='5';
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_BUSY);
    request.operation_id[0]='2';state.record.correction.pending=false;
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_REPLAY_COMPLETE);
    state.record.integrity_flags=METER_INTEGRITY_CORRECTION_UNCERTAIN;
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_REPLAY_UNCERTAIN);
    state.record.integrity_flags=0;
    request.operation_id[0]='5';
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_CONFLICT);
    state.record.integrity_flags=METER_INTEGRITY_CORRECTION_UNCERTAIN;state.absolute_valid=false;
    strcpy(request.expected_epoch,state.record.counter_epoch);request.expected_revision=1;
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_NEW);
    assert(meter_correction_make_record(&state,&request,"77777777777777777777777777777777",
        "44444444444444444444444444444444",1234,false,0,&candidate));
    assert(!(candidate.integrity_flags&METER_INTEGRITY_CORRECTION_UNCERTAIN)&&!candidate.correction.previous_valid);

    memset(&state,0,sizeof(state));strcpy(state.storage_state,"UNCOMMISSIONED");
    state.record.impulses_per_kwh=1600;
    strcpy(state.record.device_id,"meter");strcpy(state.record.meter_id,"main");
    memset(&request,0,sizeof(request));request.kind=METER_CORRECTION_COMMISSION;request.requested_k=1600;
    strcpy(request.operation_id,"66666666666666666666666666666666");
    strcpy(request.expected_boot_id,"44444444444444444444444444444444");
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_NEW);
    assert(meter_correction_make_record(&state,&request,"33333333333333333333333333333333",
        "44444444444444444444444444444444",0,false,0,&candidate));
    assert(candidate.correction.kind==METER_CORRECTION_COMMISSION&&!candidate.correction.previous_valid);
    assert(candidate.initial_mwh==0&&candidate.generation==1&&meter_record_valid(&candidate));
    request.requested_k=0;
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_INVALID);
}
