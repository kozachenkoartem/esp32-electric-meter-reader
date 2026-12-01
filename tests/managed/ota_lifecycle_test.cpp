#include "meter_ota.h"
#include "meter_ota.hpp"
#include "meter_network.h"
#include "device_storage/kv.hpp"
#include "device_ota/kv_storage.hpp"
#include "device_ota/target_esp.hpp"
#include "pulse_counter.h"
#include "runtime.hpp"
extern "C" {
#include "meter_state.h"
#include "meter_status.h"
#include "esp_image_format.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_app_desc.h"
#include "freertos/task.h"
}
#include "cJSON.h"
#include <atomic>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

namespace {
using namespace std::chrono_literals;
std::atomic<bool> paused{false},sealed{false},counter_failure{false},metadata_failure{false},validation_failure{false},uncertain_selection{false};
std::atomic<unsigned> holds{0},next_hold{1},restarts{0},selections{0},rollbacks{0};
esp_partition_t running{ESP_PARTITION_TYPE_APP,0x10,0x60000,0x1d0000,"ota_0"};
esp_partition_t target{ESP_PARTITION_TYPE_APP,0x11,0x230000,0x1d0000,"ota_1"};
std::atomic<const esp_partition_t*> selected{&running};
std::atomic<esp_ota_img_states_t> running_state{ESP_OTA_IMG_VALID};
std::atomic<bool> counter_ready{true};
std::atomic<bool> metadata_missing{false};
std::atomic<bool> target_metadata_missing{false};
class Store final : public device_storage::KeyValueStore {
public:
    device_storage::Result get(const std::string& key,std::vector<uint8_t>* out) const override {
        std::lock_guard<std::mutex> guard(mutex);const auto found=values.find(key);
        if(found==values.end())return device_storage::Result::NotFound;
        *out=found->second;return device_storage::Result::Ok;
    }
    device_storage::Result put(const std::string& key,const std::vector<uint8_t>& value) override {
        std::lock_guard<std::mutex> guard(mutex);values[key]=value;
        return key=="restart_ckpt"&&metadata_failure ? device_storage::Result::Failed : device_storage::Result::Ok;
    }
    device_storage::Result erase(const std::string& key) override {
        std::lock_guard<std::mutex> guard(mutex);return values.erase(key) ? device_storage::Result::Ok : device_storage::Result::NotFound;
    }
private:
    mutable std::mutex mutex;
    std::map<std::string,std::vector<uint8_t>> values;
} store;
struct Message { int status=200;std::string body=std::string(64,'x'),response;size_t consumed=0; };
template<class Predicate> bool wait_for(Predicate predicate) {
    const auto end=std::chrono::steady_clock::now()+5s;
    while(std::chrono::steady_clock::now()<end){if(predicate())return true;std::this_thread::sleep_for(1ms);}return false;
}
Message upload() {
    auto port=meter_ota_port();assert(port);Message message;httpd_req_t request{};
    request.uri="/api/ota/upload";request.content_len=message.body.size();request.test_data=&message;
    device_web::handle_ota_upload(&request,*port,{0x1d0000,4096,1024,300000,10000});
    return message;
}
bool idle() {
    auto* json=cJSON_Parse(meter_ota_status_json().c_str());assert(json);
    bool result=cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(json,"in_progress"));cJSON_Delete(json);return result;
}
}

device_storage::KeyValueStore& meter_config_store() { return store; }
extern "C" void meter_network_snapshot(meter_network_snapshot_t* out) { *out={};out->started=true;out->ap_active=true; }
extern "C" uint32_t meter_network_hold() { unsigned zero=0,token=next_hold++;return holds.compare_exchange_strong(zero,token) ? token : 0; }
extern "C" void meter_network_release_hold(uint32_t token) { unsigned expected=token;assert(holds.compare_exchange_strong(expected,0)); }
extern "C" bool meter_network_begin_background() { return holds==0; }
extern "C" void meter_network_end_background() {}
extern "C" void meter_network_set_poll_observer(meter_network_poll_observer_t) {}
extern "C" void meter_state_snapshot(meter_snapshot_t* out) { *out={};out->write_allowed=counter_ready;strcpy(out->storage_state,counter_ready ? "READY" : "READ_ERROR"); }
extern "C" const char* meter_boot_id() { return "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"; }
extern "C" const char* meter_mode() { return "test"; }
extern "C" esp_err_t pulse_counter_pause_for_restart(uint32_t,uint32_t* ticket) { assert(!paused.exchange(true));*ticket=41;return ESP_OK; }
extern "C" void pulse_counter_resume_after_failed_restart(uint32_t ticket) { assert(ticket==41&&paused.exchange(false)); }
extern "C" void pulse_counter_snapshot(pulse_counter_snapshot_t* out) { *out={};out->restart_cutoff_us=1000; }
extern "C" esp_err_t meter_storage_checkpoint_for_restart(uint32_t,meter_record_t* out,uint32_t* ticket) {
    assert(paused);*ticket=0;if(counter_failure)return ESP_ERR_INVALID_STATE;
    sealed=true;*ticket=51;*out={};out->pulse_total=100;out->generation=8;out->current_mwh=62500;out->impulses_per_kwh=1600;
    strcpy(out->device_id,"meter-main");strcpy(out->meter_id,"main");strcpy(out->counter_epoch,"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");return ESP_OK;
}
extern "C" void meter_storage_cancel_restart(uint32_t ticket) { assert(ticket==51&&sealed.exchange(false)); }
extern "C" const esp_partition_t* esp_ota_get_running_partition() { return &running; }
extern "C" const esp_partition_t* esp_ota_get_boot_partition() { return selected; }
extern "C" const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t*) { return &target; }
extern "C" const esp_partition_t* esp_partition_find_first(int,int subtype,const char*) { return subtype==running.subtype ? &running : &target; }
extern "C" esp_err_t esp_ota_get_state_partition(const esp_partition_t* partition,esp_ota_img_states_t* out) {
    *out=partition==&running ? running_state.load() : ESP_OTA_IMG_NEW;
    return (partition==&running&&metadata_missing)||(partition==&target&&target_metadata_missing) ? ESP_ERR_NOT_FOUND : ESP_OK;
}
extern "C" esp_err_t esp_ota_begin(const esp_partition_t*,size_t,esp_ota_handle_t* out) { *out=1;return ESP_OK; }
extern "C" esp_err_t esp_ota_write(esp_ota_handle_t,const void*,size_t) { return ESP_OK; }
extern "C" esp_err_t esp_ota_end(esp_ota_handle_t) { return ESP_OK; }
extern "C" esp_err_t esp_ota_abort(esp_ota_handle_t) { return ESP_OK; }
extern "C" esp_err_t esp_ota_set_boot_partition(const esp_partition_t* partition) {
    if(partition==&running){selected=partition;return ESP_OK;}
    assert(paused&&sealed&&holds);std::vector<uint8_t> bytes;assert(store.get("restart_ckpt",&bytes)==device_storage::Result::Ok);
    ++selections;selected=partition;return uncertain_selection ? ESP_FAIL : ESP_OK;
}
extern "C" bool esp_ota_check_rollback_is_possible() { return true; }
extern "C" esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot() { ++rollbacks;return ESP_OK; }
extern "C" esp_err_t esp_ota_mark_app_valid_cancel_rollback() { metadata_missing=false;running_state=ESP_OTA_IMG_VALID;return ESP_OK; }
extern "C" esp_err_t esp_image_verify(int,const esp_partition_pos_t*,esp_image_metadata_t* out) { out->image_len=64;return validation_failure ? ESP_FAIL : ESP_OK; }
extern "C" uint32_t esp_random() { static std::atomic<unsigned> value{1};return value++; }
extern "C" void mbedtls_sha256_init(mbedtls_sha256_context*) {}
extern "C" void mbedtls_sha256_free(mbedtls_sha256_context*) {}
extern "C" int mbedtls_sha256_starts(mbedtls_sha256_context*,int) { return 0; }
extern "C" int mbedtls_sha256_update(mbedtls_sha256_context*,const unsigned char*,size_t) { return 0; }
extern "C" int mbedtls_sha256_finish(mbedtls_sha256_context*,unsigned char* out) { memset(out,0x5a,32);return 0; }
extern "C" esp_err_t esp_task_wdt_reconfigure(const esp_task_wdt_config_t*) { return ESP_OK; }
extern "C" esp_err_t esp_task_wdt_add_user(const char*,esp_task_wdt_user_handle_t* out) { *out=reinterpret_cast<void*>(1);return ESP_OK; }
extern "C" esp_err_t esp_task_wdt_reset_user(esp_task_wdt_user_handle_t) { return ESP_OK; }
extern "C" esp_err_t esp_task_wdt_delete_user(esp_task_wdt_user_handle_t) { return ESP_OK; }
extern "C" void esp_restart() { ++restarts;vTaskDelete(nullptr); }
extern "C" const esp_app_desc_t* esp_app_get_description() { static const esp_app_desc_t version{"test"};return &version; }
extern "C" size_t httpd_req_get_hdr_value_len(httpd_req_t*,const char* name) { return strcmp(name,"Content-Type")==0 ? strlen("application/octet-stream") : 0; }
extern "C" esp_err_t httpd_req_get_hdr_value_str(httpd_req_t*,const char*,char* out,size_t size) { snprintf(out,size,"application/octet-stream");return ESP_OK; }
extern "C" int httpd_req_recv(httpd_req_t* request,char* out,size_t size) { auto& msg=*static_cast<Message*>(request->test_data);size=std::min(size,msg.body.size()-msg.consumed);memcpy(out,msg.body.data()+msg.consumed,size);msg.consumed+=size;return size; }
extern "C" esp_err_t httpd_resp_set_hdr(httpd_req_t*,const char*,const char*) { return ESP_OK; }
extern "C" esp_err_t httpd_resp_set_type(httpd_req_t*,const char*) { return ESP_OK; }
extern "C" esp_err_t httpd_resp_set_status(httpd_req_t* request,const char* status) { static_cast<Message*>(request->test_data)->status=atoi(status);return ESP_OK; }
extern "C" esp_err_t httpd_resp_send(httpd_req_t* request,const char* bytes,ssize_t size) { static_cast<Message*>(request->test_data)->response.assign(bytes,size);return ESP_OK; }

int main(int argc,char** argv)
{
    assert(argc==2);std::string scenario=argv[1];
    if(scenario=="rollback"){running_state=ESP_OTA_IMG_PENDING_VERIFY;counter_ready=false;}
    if(scenario=="baseline")metadata_missing=true;
    if(scenario=="task_error"||scenario=="pending_task_error"){
        if(scenario=="pending_task_error"){running_state=ESP_OTA_IMG_PENDING_VERIFY;counter_ready=false;}
        fake_runtime::fail_next_task();assert(meter_ota_initialize()==ESP_ERR_NO_MEM);
        if(scenario=="pending_task_error")assert(wait_for([]{return restarts==1&&rollbacks==1;}));
        else assert(!restarts);
        assert(!meter_ota_port()&&!holds&&!paused&&!sealed);fake_runtime::stop();return 0;
    }
    assert(meter_ota_initialize()==ESP_OK);
    if(scenario=="rollback"){
        meter_ota_fail();assert(wait_for([]{return restarts==1;}));assert(rollbacks==1&&!holds&&!paused&&!sealed);
    }else{
        if(scenario=="baseline")assert(!meter_ota_confirm_baseline()&&!holds);
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        if(scenario=="baseline"){
            assert(meter_ota_confirm_baseline());assert(wait_for([]{return idle();}));
            assert(!paused&&!sealed&&!restarts&&!holds&&!metadata_missing);fake_runtime::stop();return 0;
        }
        if(scenario=="counter_error")counter_failure=true;
        if(scenario=="metadata_error")metadata_failure=true;
        if(scenario=="cancel")validation_failure=true;
        if(scenario=="uncertain")uncertain_selection=true;
        if(scenario=="forward_error"||scenario=="forward_success"||scenario=="abandoned"){
            device_ota::KvJournalStorage storage(store,"ota_attempt");device_ota::JournalFaultLatch latch;
            device_ota::Journal journal(storage,latch,{0x1d0000,0x10,0x11});
            device_ota::JournalEntry entry;entry.phase=device_ota::JournalPhase::SelectionAttempted;entry.attempt_id=5;entry.image_size=64;entry.target_subtype=0x11;
            if(scenario=="abandoned")entry.phase=device_ota::JournalPhase::Prepared;
            assert(journal.save(entry)==device_ota::StorageResult::Ok);
            selected=scenario=="abandoned" ? &running : &target;counter_failure=scenario=="forward_error";
            target_metadata_missing=scenario=="abandoned";
            meter_ota_poll();
            if(scenario=="abandoned"){
                assert(journal.load(&entry)==device_ota::StorageResult::NotFound);
                target_metadata_missing=false;assert(upload().status==202);assert(wait_for([]{return restarts==1;}));
            }else if(counter_failure){assert(wait_for([]{return idle();}));assert(!restarts&&!holds&&!paused&&!sealed);}
            else{assert(wait_for([]{return restarts==1;}));assert(paused&&sealed&&holds&&!selections);}
        }else{
            const auto response=upload();
            if(scenario=="success"||scenario=="uncertain"){
                assert(response.status==202);assert(wait_for([]{return restarts==1;}));assert(selections==1&&paused&&sealed&&holds);
            }else{
                assert(response.status==(scenario=="cancel" ? 400 : 503));
                assert(wait_for([]{return idle();}));assert(!restarts&&!selections&&!holds&&!paused&&!sealed);
                if(scenario=="cancel"){
                    validation_failure=false;const auto retry=upload();assert(retry.status==202);assert(wait_for([]{return restarts==1;}));
                }
            }
        }
    }
    fake_runtime::stop();
}
