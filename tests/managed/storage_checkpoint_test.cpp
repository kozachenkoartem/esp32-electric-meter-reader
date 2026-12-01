extern "C" {
#include "meter_storage.h"
#include "meter_state.h"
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
std::array<unsigned char,METER_RECORD_BYTES> committed,pending;
bool block_commit,commit_entered,fail_commit,fail_read;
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
void setup(bool broken_read=false) {
    assert(meter_state_init());
    auto record=snapshot().record;
    strcpy(record.counter_epoch,"0123456789abcdef0123456789abcdef");
    record.generation=7;record.pulse_total=100;
    assert(meter_energy(record.initial_mwh,record.pulse_total,record.impulses_per_kwh,&record.current_mwh,&record.remainder));
    assert(meter_record_encode(&record,committed.data()));
    fail_read=broken_read;
    assert(meter_storage_start(true)==ESP_OK);
    assert(wait_for([&]{return strcmp(snapshot().storage_state,broken_read ? "READ_ERROR" : "READY")==0;}));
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
    assert(!state.write_allowed&&state.saved_pulses==100&&state.record.pulse_total==101);
    assert(meter_storage_checkpoint_for_restart(10,&saved,&ticket)==ESP_ERR_INVALID_STATE);
    assert(writes==1);
    meter_record_t durable;
    assert(meter_record_decode(committed.data(),committed.size(),&durable)&&durable.pulse_total==101);
}
void read_error_test() {
    setup(true);meter_state_pulse(esp_timer_get_time());
    meter_record_t saved;uint32_t ticket=0;
    assert(meter_storage_checkpoint_for_restart(10,&saved,&ticket)==ESP_ERR_INVALID_STATE);
    assert(!snapshot().absolute_valid&&snapshot().boot_pulses==1&&writes==0);
}
}

extern "C" esp_err_t meter_persistence_initialize() { return ESP_OK; }
extern "C" esp_err_t meter_persistence_lock() { persistence_mutex.lock();persistence_locked=true;return ESP_OK; }
extern "C" void meter_persistence_unlock() { assert(persistence_locked);persistence_locked=false;persistence_mutex.unlock(); }
extern "C" esp_err_t nvs_flash_init() { return ESP_OK; }
extern "C" void esp_fill_random(void* out,size_t size) { std::memset(out,7,size); }
extern "C" esp_err_t nvs_open(const char* name,unsigned,nvs_handle_t* handle) { assert(strcmp(name,"meter_test")==0);*handle=1;return ESP_OK; }
extern "C" esp_err_t nvs_get_blob(nvs_handle_t,const char* key,void* out,size_t* size) {
    std::lock_guard<std::mutex> guard(io_mutex);assert(strcmp(key,"snapshot")==0&&*size>=committed.size());
    if(fail_read)return ESP_ERR_INVALID_STATE;
    std::memcpy(out,committed.data(),committed.size());*size=committed.size();return ESP_OK;
}
extern "C" esp_err_t nvs_set_blob(nvs_handle_t,const char* key,const void* bytes,size_t size) {
    assert(persistence_locked&&strcmp(key,"snapshot")==0&&size==pending.size());
    std::lock_guard<std::mutex> guard(io_mutex);std::memcpy(pending.data(),bytes,size);++writes;return ESP_OK;
}
extern "C" esp_err_t nvs_commit(nvs_handle_t) {
    assert(persistence_locked);std::unique_lock<std::mutex> guard(io_mutex);commit_entered=true;io_changed.notify_all();
    io_changed.wait(guard,[]{return !block_commit;});committed=pending;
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
    else assert(false);
    fake_runtime::stop();
}
