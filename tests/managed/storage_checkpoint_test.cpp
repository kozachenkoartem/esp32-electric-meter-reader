extern "C" {
#include "meter_storage.h"
#include "meter_state.h"
#include "meter_correction.h"
#include "nvs.h"
#include "esp_timer.h"
}
#include "runtime.hpp"
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

namespace {
using namespace std::chrono_literals;
std::mutex io_mutex, persistence_mutex;
std::condition_variable io_changed;
std::array<unsigned char,METER_RECORD_V2_BYTES> committed,pending;
size_t committed_size=METER_RECORD_BYTES,pending_size=METER_RECORD_BYTES;
bool block_commit,commit_entered,fail_commit,fail_read,record_missing;
std::atomic<unsigned> writes{0};
thread_local bool persistence_locked;
template<class Predicate> bool wait_for(Predicate predicate) {
    const auto end=std::chrono::steady_clock::now()+2s;
    while(std::chrono::steady_clock::now()<end) {
        if(predicate())return true;
        std::this_thread::sleep_for(1ms);
    }
    return false;
}
meter_snapshot_t snapshot() { meter_snapshot_t out;meter_state_snapshot(&out);return out; }
void setup(bool broken_read=false,bool v2=false,bool pending_correction=false,unsigned boot_pulses=0,bool fail_boot_write=false,
           bool configured=true,bool wrong_identity=false,bool install_unconfirmed=false) {
    assert(meter_state_init());
    auto record=snapshot().record;
    strcpy(record.counter_epoch,"0123456789abcdef0123456789abcdef");
    record.generation=7;record.pulse_total=100;
    assert(meter_energy(record.initial_mwh,record.pulse_total,record.impulses_per_kwh,&record.current_mwh,&record.remainder));
    if(v2){
        record.initial_mwh=12567500000ULL;record.impulses_per_kwh=1000;
        assert(meter_energy(record.initial_mwh,record.pulse_total,record.impulses_per_kwh,&record.current_mwh,&record.remainder));
        record.record_version=METER_RECORD_VERSION_CORRECTION;
        record.correction.revision=1;record.correction.boot_sequence=1;record.correction.previous_mwh=12;
        record.correction.requested_mwh=record.initial_mwh;
        record.correction.previous_k=record.correction.requested_k=record.impulses_per_kwh;
        record.correction.kind=METER_CORRECTION_READING;record.correction.pending=pending_correction;
        record.correction.install_unconfirmed=install_unconfirmed;
        strcpy(record.correction.operation_id,"11111111111111111111111111111111");
        strcpy(record.correction.previous_epoch,"22222222222222222222222222222222");
        strcpy(record.correction.origin_boot_id,"33333333333333333333333333333333");
        if(wrong_identity)strcpy(record.device_id,"other-meter");
    }
    assert(meter_record_encode_sized(&record,committed.data(),committed.size(),&committed_size));
    for(unsigned i=0;i<boot_pulses;++i)meter_state_pulse(esp_timer_get_time());
    fail_read=broken_read;
    fail_commit=fail_boot_write;
    assert(meter_storage_start(configured)==ESP_OK);
    const char* expected=broken_read ? "READ_ERROR" : fail_boot_write ? "COMMIT_UNCERTAIN" :
        (wrong_identity||(!configured&&!v2)) ? "CONFIG_MISMATCH" : "READY";
    assert(wait_for([&]{return strcmp(snapshot().storage_state,expected)==0;}));
}
void seal_test() {
    setup();meter_record_t saved;uint32_t ticket=0;
    assert(meter_storage_checkpoint_for_restart(500,&saved,&ticket)==ESP_OK);
    assert(ticket&&saved.pulse_total==100&&saved.generation==7&&writes==0);
    meter_state_pulse(esp_timer_get_time());
    fake_runtime::advance_ms(600000);std::this_thread::sleep_for(20ms);
    assert(snapshot().saved_pulses==100&&writes==0);
    meter_storage_cancel_restart(ticket+1);
    fake_runtime::advance_ms(600000);std::this_thread::sleep_for(20ms);
    assert(snapshot().saved_pulses==100&&writes==0);
    meter_storage_cancel_restart(ticket);
    assert(wait_for([]{return snapshot().saved_pulses==101;}));
    assert(writes==1);
    uint32_t next=0;
    assert(meter_storage_checkpoint_for_restart(500,&saved,&next)==ESP_OK&&next!=ticket);
    meter_storage_cancel_restart(ticket);
    meter_state_pulse(esp_timer_get_time());fake_runtime::advance_ms(600000);std::this_thread::sleep_for(20ms);
    assert(snapshot().saved_pulses==101);
    meter_storage_cancel_restart(next);
    assert(wait_for([]{return snapshot().saved_pulses==102;}));
}
void timeout_test() {
    setup();meter_state_pulse(esp_timer_get_time());
    {std::lock_guard<std::mutex> guard(io_mutex);block_commit=true;}
    meter_record_t saved;uint32_t ticket=0;esp_err_t result=ESP_OK;
    std::thread request([&]{result=meter_storage_checkpoint_for_restart(5000,&saved,&ticket);});
    {
        std::unique_lock<std::mutex> guard(io_mutex);
        assert(io_changed.wait_for(guard,2s,[]{return commit_entered;}));
    }
    fake_runtime::advance_ms(10000);request.join();
    assert(result==ESP_ERR_TIMEOUT&&ticket==0);
    assert(meter_storage_checkpoint_for_restart(10,&saved,&ticket)==ESP_ERR_INVALID_STATE);
    meter_state_pulse(esp_timer_get_time());
    {std::lock_guard<std::mutex> guard(io_mutex);block_commit=false;io_changed.notify_all();}
    assert(wait_for([]{return snapshot().saved_pulses==101;}));
    assert(wait_for([&]{return meter_storage_checkpoint_for_restart(500,&saved,&ticket)==ESP_OK;}));
    assert(saved.pulse_total==102&&ticket&&writes==2);
    meter_storage_cancel_restart(ticket);
}
void error_test() {
    setup();fail_commit=true;meter_state_pulse(esp_timer_get_time());
    meter_record_t saved;uint32_t ticket=0;
    assert(meter_storage_checkpoint_for_restart(500,&saved,&ticket)!=ESP_OK&&ticket==0);
    const auto state=snapshot();
    assert(!state.write_allowed&&!state.absolute_valid&&state.saved_pulses==100&&state.record.pulse_total==101);
    assert(meter_storage_checkpoint_for_restart(10,&saved,&ticket)==ESP_ERR_INVALID_STATE);
    assert(writes==1);
    meter_record_t durable;
    assert(meter_record_decode(committed.data(),committed_size,&durable)&&durable.pulse_total==101);
}
void read_error_test() {
    setup(true);meter_state_pulse(esp_timer_get_time());
    meter_record_t saved;uint32_t ticket=0;
    assert(meter_storage_checkpoint_for_restart(10,&saved,&ticket)==ESP_ERR_INVALID_STATE);
    assert(!snapshot().absolute_valid&&snapshot().boot_pulses==1&&writes==0);
}
void v2_restore_test() {
    setup(false,true);meter_record_t saved;uint32_t ticket=0;
    assert(snapshot().record.record_version==METER_RECORD_VERSION_CORRECTION);
    assert(snapshot().absolute_valid&&snapshot().record.initial_mwh==12567500000ULL&&snapshot().record.impulses_per_kwh==1000);
    assert(snapshot().record.correction.boot_sequence==2&&writes==1);
    assert(meter_storage_checkpoint_for_restart(500,&saved,&ticket)==ESP_OK);
    assert(saved.correction.revision==1&&saved.correction.boot_sequence==2&&saved.pulse_total==100&&committed_size==METER_RECORD_V2_BYTES);
    meter_storage_cancel_restart(ticket);
    meter_state_pulse(esp_timer_get_time());fake_runtime::advance_ms(600000);
    assert(wait_for([]{return snapshot().saved_pulses==101;}));
    meter_record_t durable;
    assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(durable.pulse_total==101&&durable.correction.revision==1&&committed_size==METER_RECORD_V2_BYTES);
}
void v2_pending_restore_test() {
    setup(false,true,true,3);
    const auto state=snapshot();
    assert(!state.absolute_valid&&state.write_allowed&&state.record.correction.pending);
    assert(state.record.pulse_total==103&&state.saved_pulses==100&&state.boot_pulses==3);
    meter_state_pulse(esp_timer_get_time());fake_runtime::advance_ms(600000);
    assert(wait_for([]{return snapshot().saved_pulses==104;}));
    meter_record_t durable;
    assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(durable.pulse_total==104&&durable.correction.pending&&durable.correction.revision==1);
    assert(!snapshot().absolute_valid);
}
void v2_boot_write_uncertain_test() {
    setup(false,true,false,3,true);
    const auto state=snapshot();
    assert(!state.absolute_valid&&!state.write_allowed&&state.boot_pulses==3);
    meter_record_t durable;
    assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(durable.correction.boot_sequence==2&&durable.pulse_total==100);
}
void correction_finish_writer_test() {
    setup(false,true,true,3);
    {std::lock_guard<std::mutex> guard(io_mutex);block_commit=true;commit_entered=false;}
    uint32_t ticket=0;
    assert(meter_storage_finish_correction(1,"11111111111111111111111111111111",&ticket)==ESP_OK&&ticket);
    {std::unique_lock<std::mutex> guard(io_mutex);assert(io_changed.wait_for(guard,2s,[]{return commit_entered;}));}
    meter_state_pulse(esp_timer_get_time());meter_state_pulse(esp_timer_get_time());
    {std::lock_guard<std::mutex> guard(io_mutex);block_commit=false;io_changed.notify_all();}
    esp_err_t result=ESP_FAIL;
    assert(wait_for([&]{return meter_storage_take_correction_result(ticket,&result);}));
    assert(result==ESP_OK);
    const auto state=snapshot();
    assert(state.absolute_valid&&!state.record.correction.pending&&state.record.pulse_total==105&&state.saved_pulses==103);
    meter_record_t durable;
    assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(!durable.correction.pending&&durable.pulse_total==103&&durable.correction.revision==1);
}
void correction_finish_uncertain_test() {
    setup(false,true,true,0);
    fail_commit=true;uint32_t ticket=0;
    assert(meter_storage_finish_correction(1,"11111111111111111111111111111111",&ticket)==ESP_OK);
    esp_err_t result=ESP_OK;
    assert(wait_for([&]{return meter_storage_take_correction_result(ticket,&result);}));
    const auto state=snapshot();
    assert(result!=ESP_OK&&!state.absolute_valid&&!state.write_allowed&&state.record.correction.pending);
    meter_record_t durable;
    assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(!durable.correction.pending);
}
void correction_recover_unconfirmed_test() {
    setup(false,true,true,0,false,true,false,true);
    uint32_t ticket=0;
    assert(meter_storage_finish_uncertain_correction(1,"11111111111111111111111111111111",&ticket)==ESP_OK);
    esp_err_t result=ESP_FAIL;assert(wait_for([&]{return meter_storage_take_correction_result(ticket,&result);}));
    const auto state=snapshot();
    assert(result==ESP_OK&&!state.absolute_valid&&state.write_allowed&&!state.record.correction.pending);
    assert(state.record.integrity_flags&METER_INTEGRITY_CORRECTION_UNCERTAIN);
    meter_record_t durable;assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(!durable.correction.pending&&!durable.correction.install_unconfirmed);
    assert(durable.integrity_flags&METER_INTEGRITY_CORRECTION_UNCERTAIN);
    meter_correction_request_t request{};
    request.kind=METER_CORRECTION_READING;
    request.requested_mwh=durable.correction.requested_mwh;
    request.requested_k=durable.correction.requested_k;
    strcpy(request.operation_id,durable.correction.operation_id);
    strcpy(request.expected_epoch,durable.correction.previous_epoch);
    strcpy(request.expected_boot_id,durable.correction.origin_boot_id);
    assert(meter_correction_classify(&state,&request)==METER_CORRECTION_REPLAY_UNCERTAIN);
    auto restored=state;restored.record=durable;
    assert(meter_correction_classify(&restored,&request)==METER_CORRECTION_REPLAY_UNCERTAIN);
}
void v2_unconfigured_restore_test() {
    setup(false,true,false,0,false,false);
    const auto state=snapshot();
    assert(state.absolute_valid&&state.write_allowed&&state.record.initial_mwh==12567500000ULL);
}
void v1_unconfigured_reject_test() {
    setup(false,false,false,0,false,false);
    assert(!snapshot().write_allowed&&!snapshot().absolute_valid&&writes==0);
}
void v2_wrong_identity_test() {
    setup(false,true,false,0,false,true,true);
    assert(!snapshot().write_allowed&&!snapshot().absolute_valid&&writes==0);
    meter_record_t durable;
    assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(durable.correction.boot_sequence==1&&durable.generation==7);
}
void uncommissioned_test() {
    assert(!meter_state_init());record_missing=true;
    assert(meter_storage_start(false)==ESP_OK);
    assert(wait_for([]{return strcmp(snapshot().storage_state,"UNCOMMISSIONED")==0;}));
    meter_state_pulse(esp_timer_get_time());
    const auto state=snapshot();
    assert(!state.write_allowed&&!state.absolute_valid&&state.boot_pulses==1&&writes==0);
    auto configured=state.record;
    configured.record_version=METER_RECORD_VERSION_CORRECTION;
    configured.initial_mwh=configured.current_mwh=123456000ULL;
    configured.pulse_total=0;configured.remainder=0;configured.generation=1;
    configured.correction.revision=1;configured.correction.boot_sequence=1;
    configured.correction.previous_mwh=0;configured.correction.requested_mwh=configured.initial_mwh;
    configured.correction.previous_k=configured.correction.requested_k=configured.impulses_per_kwh;
    configured.correction.kind=METER_CORRECTION_COMMISSION;configured.correction.pending=true;configured.correction.install_unconfirmed=true;
    strcpy(configured.correction.operation_id,"11111111111111111111111111111111");
    strcpy(configured.correction.previous_epoch,"00000000000000000000000000000000");
    strcpy(configured.correction.origin_boot_id,"33333333333333333333333333333333");
    strcpy(configured.counter_epoch,"44444444444444444444444444444444");
    uint32_t ticket=0;
    assert(meter_storage_begin_correction(&state,&configured,&ticket)==ESP_OK&&ticket);
    esp_err_t result=ESP_FAIL;
    assert(wait_for([&]{return meter_storage_take_correction_result(ticket,&result);}));
    assert(result==ESP_OK);
    const auto installed=snapshot();
    assert(installed.write_allowed&&!installed.absolute_valid&&installed.record.pulse_total==0);
    assert(installed.record.initial_mwh==123456000ULL&&installed.record.correction.pending);
    meter_record_t durable;assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(durable.correction.pending&&!durable.correction.install_unconfirmed&&durable.correction.kind==METER_CORRECTION_COMMISSION);
    meter_state_pulse(esp_timer_get_time());
    assert(meter_storage_finish_correction(1,configured.correction.operation_id,&ticket)==ESP_OK);
    result=ESP_FAIL;assert(wait_for([&]{return meter_storage_take_correction_result(ticket,&result);}));
    const auto finished=snapshot();
    assert(result==ESP_OK&&finished.absolute_valid&&finished.write_allowed&&!finished.record.correction.pending);
    assert(finished.record.pulse_total==1&&finished.record.initial_mwh==123456000ULL);
    assert(meter_record_decode(committed.data(),committed_size,&durable)&&!durable.correction.pending&&durable.pulse_total==1);
}
void configured_missing_test() {
    assert(meter_state_init());record_missing=true;
    assert(meter_storage_start(true)==ESP_OK);
    assert(wait_for([]{return strcmp(snapshot().storage_state,"UNCOMMISSIONED")==0;}));
    const auto before=snapshot();
    assert(!before.write_allowed&&!before.absolute_valid&&writes==0);
    meter_correction_request_t request{};
    request.kind=METER_CORRECTION_COMMISSION;request.requested_mwh=123456000;request.requested_k=1600;
    strcpy(request.operation_id,"11111111111111111111111111111111");
    strcpy(request.expected_boot_id,"33333333333333333333333333333333");
    meter_record_t candidate;
    assert(meter_correction_make_record(&before,&request,"44444444444444444444444444444444",
        request.expected_boot_id,0,false,0,&candidate));
    uint32_t ticket=0;assert(meter_storage_begin_correction(&before,&candidate,&ticket)==ESP_OK);
    esp_err_t result=ESP_FAIL;assert(wait_for([&]{return meter_storage_take_correction_result(ticket,&result);}));
    assert(result==ESP_OK&&!snapshot().absolute_valid&&snapshot().record.correction.pending);
    assert(meter_storage_finish_correction(1,request.operation_id,&ticket)==ESP_OK);
    assert(wait_for([&]{return meter_storage_take_correction_result(ticket,&result);}));
    assert(result==ESP_OK&&snapshot().absolute_valid&&snapshot().record.initial_mwh==request.requested_mwh);
}
meter_record_t correction_for(const meter_snapshot_t& before) {
    auto corrected=before.record;
    corrected.record_version=METER_RECORD_VERSION_CORRECTION;
    corrected.initial_mwh=12567500000ULL;corrected.current_mwh=corrected.initial_mwh;
    corrected.impulses_per_kwh=1000;corrected.pulse_total=0;corrected.remainder=0;
    corrected.generation=before.saved_generation+1;
    corrected.correction.revision=1;corrected.correction.boot_sequence=1;corrected.correction.previous_mwh=before.record.current_mwh;
    corrected.correction.requested_mwh=corrected.initial_mwh;
    corrected.correction.previous_k=before.record.impulses_per_kwh;
    corrected.correction.requested_k=corrected.impulses_per_kwh;
    corrected.correction.kind=METER_CORRECTION_READING;corrected.correction.pending=true;corrected.correction.install_unconfirmed=true;
    corrected.correction.previous_valid=before.absolute_valid;
    strcpy(corrected.correction.operation_id,"11111111111111111111111111111111");
    strcpy(corrected.correction.previous_epoch,before.record.counter_epoch);
    strcpy(corrected.correction.origin_boot_id,"33333333333333333333333333333333");
    strcpy(corrected.counter_epoch,"44444444444444444444444444444444");
    return corrected;
}
void correction_state_install_test() {
    setup();
    const auto before=snapshot();
    auto corrected=correction_for(before);
    corrected.correction.boot_sequence=2;
    assert(!meter_state_install_correction(&before,&corrected));
    corrected.correction.boot_sequence=1;
    assert(meter_state_install_correction(&before,&corrected));
    auto current=snapshot();
    assert(current.record.pulse_total==0&&current.saved_pulses==0&&!current.absolute_valid);
    assert(current.record.initial_mwh==12567500000ULL&&current.record.impulses_per_kwh==1000);
    assert(current.saved_generation==corrected.generation&&current.last_interval_us==0);
    meter_state_pulse(esp_timer_get_time());
    current=snapshot();
    assert(current.record.pulse_total==1&&current.record.current_mwh==12567501000ULL&&!current.absolute_valid);
    assert(!meter_state_install_correction(&before,&corrected));
    assert(snapshot().record.pulse_total==1);
    auto installed=current.record;
    installed.correction.install_unconfirmed=false;installed.generation=current.saved_generation+1;
    meter_state_pulse(esp_timer_get_time());
    assert(meter_state_confirm_correction_install(&installed));
    current=snapshot();
    assert(current.record.pulse_total==2&&current.saved_pulses==1&&current.record.correction.pending);
    assert(!current.record.correction.install_unconfirmed&&!current.absolute_valid);
    auto completed=current.record;
    completed.correction.pending=false;completed.generation=current.saved_generation+1;
    meter_state_pulse(esp_timer_get_time());
    assert(meter_state_finish_correction(&completed));
    const auto finished=snapshot();
    assert(finished.absolute_valid&&!finished.record.correction.pending);
    assert(finished.record.pulse_total==3&&finished.saved_pulses==2&&finished.record.current_mwh==12567503000ULL);
    assert(finished.saved_generation==completed.generation);
}
void correction_late_pulses_test() {
    setup();const auto before=snapshot();const auto corrected=correction_for(before);
    meter_state_pulse(esp_timer_get_time());meter_state_pulse(esp_timer_get_time());
    assert(meter_state_install_correction(&before,&corrected));
    const auto after=snapshot();
    assert(after.record.pulse_total==2&&after.saved_pulses==0);
    assert(after.record.current_mwh==12567502000ULL&&!after.absolute_valid);
}
void correction_uncertain_install_test() {
    setup();const auto before=snapshot();const auto corrected=correction_for(before);
    assert(meter_state_install_correction(&before,&corrected));
    auto completed=snapshot().record;
    completed.correction.pending=false;completed.correction.install_unconfirmed=false;
    completed.integrity_flags|=METER_INTEGRITY_CORRECTION_UNCERTAIN;
    completed.generation=snapshot().saved_generation+1;
    meter_state_pulse(esp_timer_get_time());
    assert(meter_state_finish_uncertain_correction(&completed));
    const auto state=snapshot();
    assert(!state.absolute_valid&&state.write_allowed&&!state.record.correction.pending);
    assert((state.record.integrity_flags&METER_INTEGRITY_CORRECTION_UNCERTAIN)!=0&&state.record.pulse_total==1);
    meter_correction_request_t request{};
    request.kind=METER_CORRECTION_READING;request.expected_revision=1;request.requested_mwh=14000000;
    request.requested_k=state.record.impulses_per_kwh;
    strcpy(request.expected_epoch,state.record.counter_epoch);
    strcpy(request.operation_id,"77777777777777777777777777777777");
    strcpy(request.expected_boot_id,"33333333333333333333333333333333");
    meter_record_t next;
    assert(meter_correction_make_record(&state,&request,"88888888888888888888888888888888",
        "33333333333333333333333333333333",123,false,0,&next));
    assert(meter_state_install_correction(&state,&next));
    assert(!(snapshot().record.integrity_flags&METER_INTEGRITY_CORRECTION_UNCERTAIN));
    assert(!snapshot().absolute_valid&&snapshot().record.correction.pending);
}
void correction_begin_writer_test() {
    setup();const auto before=snapshot();const auto corrected=correction_for(before);
    {std::lock_guard<std::mutex> guard(io_mutex);block_commit=true;commit_entered=false;}
    uint32_t ticket=0;
    assert(meter_storage_begin_correction(&before,&corrected,&ticket)==ESP_OK&&ticket);
    {std::unique_lock<std::mutex> guard(io_mutex);assert(io_changed.wait_for(guard,2s,[]{return commit_entered;}));}
    meter_state_pulse(esp_timer_get_time());meter_state_pulse(esp_timer_get_time());
    {std::lock_guard<std::mutex> guard(io_mutex);block_commit=false;io_changed.notify_all();}
    esp_err_t result=ESP_FAIL;assert(wait_for([&]{return meter_storage_take_correction_result(ticket,&result);}));
    assert(result==ESP_OK);
    const auto state=snapshot();
    assert(state.record.correction.pending&&!state.record.correction.install_unconfirmed&&!state.absolute_valid&&state.record.pulse_total==2&&state.saved_pulses==2);
    meter_record_t durable;assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(durable.correction.pending&&!durable.correction.install_unconfirmed&&durable.pulse_total==2&&durable.initial_mwh==corrected.initial_mwh);
}
void correction_begin_uncertain_test() {
    setup();const auto before=snapshot();const auto corrected=correction_for(before);
    fail_commit=true;uint32_t ticket=0;
    assert(meter_storage_begin_correction(&before,&corrected,&ticket)==ESP_OK);
    esp_err_t result=ESP_OK;assert(wait_for([&]{return meter_storage_take_correction_result(ticket,&result);}));
    assert(result!=ESP_OK&&!snapshot().write_allowed&&!snapshot().absolute_valid);
    meter_record_t durable;assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(durable.correction.pending&&durable.correction.install_unconfirmed&&durable.initial_mwh==corrected.initial_mwh);
}
void correction_begin_overflow_test() {
    setup();const auto before=snapshot();auto corrected=correction_for(before);
    corrected.initial_mwh=corrected.current_mwh=corrected.correction.requested_mwh=UINT64_MAX;
    {std::lock_guard<std::mutex> guard(io_mutex);block_commit=true;commit_entered=false;}
    uint32_t ticket=0;assert(meter_storage_begin_correction(&before,&corrected,&ticket)==ESP_OK);
    {std::unique_lock<std::mutex> guard(io_mutex);assert(io_changed.wait_for(guard,2s,[]{return commit_entered;}));}
    meter_state_pulse(esp_timer_get_time());
    {std::lock_guard<std::mutex> guard(io_mutex);block_commit=false;io_changed.notify_all();}
    esp_err_t result=ESP_OK;assert(wait_for([&]{return meter_storage_take_correction_result(ticket,&result);}));
    assert(result!=ESP_OK&&!snapshot().write_allowed&&!snapshot().absolute_valid);
    meter_record_t durable;assert(meter_record_decode(committed.data(),committed_size,&durable));
    assert(durable.correction.pending&&durable.correction.install_unconfirmed&&durable.initial_mwh==UINT64_MAX);
}
}

extern "C" esp_err_t meter_persistence_initialize() { return ESP_OK; }
extern "C" esp_err_t meter_persistence_lock() { persistence_mutex.lock();persistence_locked=true;return ESP_OK; }
extern "C" void meter_persistence_unlock() { assert(persistence_locked);persistence_locked=false;persistence_mutex.unlock(); }
extern "C" esp_err_t nvs_flash_init() { return ESP_OK; }
extern "C" void esp_fill_random(void* out,size_t size) { std::memset(out,7,size); }
extern "C" esp_err_t nvs_open(const char* name,unsigned,nvs_handle_t* handle) { assert(strcmp(name,"meter_test")==0);*handle=1;return ESP_OK; }
extern "C" esp_err_t nvs_get_blob(nvs_handle_t,const char* key,void* out,size_t* size) {
    std::lock_guard<std::mutex> guard(io_mutex);assert(strcmp(key,"snapshot")==0&&*size>=committed_size);
    if(fail_read)return ESP_ERR_INVALID_STATE;
    if(record_missing)return ESP_ERR_NVS_NOT_FOUND;
    std::memcpy(out,committed.data(),committed_size);*size=committed_size;return ESP_OK;
}
extern "C" esp_err_t nvs_set_blob(nvs_handle_t,const char* key,const void* bytes,size_t size) {
    assert(persistence_locked&&strcmp(key,"snapshot")==0&&(size==METER_RECORD_BYTES||size==METER_RECORD_V2_BYTES));
    std::lock_guard<std::mutex> guard(io_mutex);std::memcpy(pending.data(),bytes,size);pending_size=size;++writes;return ESP_OK;
}
extern "C" esp_err_t nvs_commit(nvs_handle_t) {
    assert(persistence_locked);std::unique_lock<std::mutex> guard(io_mutex);commit_entered=true;io_changed.notify_all();
    io_changed.wait(guard,[]{return !block_commit;});committed=pending;committed_size=pending_size;record_missing=false;
    return fail_commit ? ESP_ERR_INVALID_STATE : ESP_OK;
}
extern "C" void nvs_close(nvs_handle_t) {}

int main(int argc,char** argv)
{
    assert(argc==2);
    if(strcmp(argv[1],"seal")==0)seal_test();
    else if(strcmp(argv[1],"timeout")==0)timeout_test();
    else if(strcmp(argv[1],"error")==0)error_test();
    else if(strcmp(argv[1],"read_error")==0)read_error_test();
    else if(strcmp(argv[1],"v2_restore")==0)v2_restore_test();
    else if(strcmp(argv[1],"v2_pending_restore")==0)v2_pending_restore_test();
    else if(strcmp(argv[1],"v2_boot_write_uncertain")==0)v2_boot_write_uncertain_test();
    else if(strcmp(argv[1],"correction_finish_writer")==0)correction_finish_writer_test();
    else if(strcmp(argv[1],"correction_finish_uncertain")==0)correction_finish_uncertain_test();
    else if(strcmp(argv[1],"correction_recover_unconfirmed")==0)correction_recover_unconfirmed_test();
    else if(strcmp(argv[1],"v2_unconfigured_restore")==0)v2_unconfigured_restore_test();
    else if(strcmp(argv[1],"v1_unconfigured_reject")==0)v1_unconfigured_reject_test();
    else if(strcmp(argv[1],"v2_wrong_identity")==0)v2_wrong_identity_test();
    else if(strcmp(argv[1],"uncommissioned")==0)uncommissioned_test();
    else if(strcmp(argv[1],"configured_missing")==0)configured_missing_test();
    else if(strcmp(argv[1],"correction_state_install")==0)correction_state_install_test();
    else if(strcmp(argv[1],"correction_late_pulses")==0)correction_late_pulses_test();
    else if(strcmp(argv[1],"correction_uncertain_install")==0)correction_uncertain_install_test();
    else if(strcmp(argv[1],"correction_begin_writer")==0)correction_begin_writer_test();
    else if(strcmp(argv[1],"correction_begin_uncertain")==0)correction_begin_uncertain_test();
    else if(strcmp(argv[1],"correction_begin_overflow")==0)correction_begin_overflow_test();
    else assert(false);
    fake_runtime::stop();
}
