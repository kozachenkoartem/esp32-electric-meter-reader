#include "meter_ota.h"
#include "meter_ota.hpp"
#include "meter_event_history.hpp"
#include "meter_network.h"
#include "device_storage/kv.hpp"
#include "device_ota/kv_storage.hpp"
#include "device_ota/target_esp.hpp"
#include "event_journal/store.hpp"
#include "event_journal/codec.hpp"
#include "event_journal/events.hpp"
#include "meter_correction_event.hpp"
#include "meter_correction_id.hpp"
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
#include <openssl/sha.h>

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
std::atomic<bool> fail_audit{false};
std::atomic<bool> target_metadata_missing{false};
std::atomic<bool> network_connected{false},network_intentional{false};
std::atomic<bool> correction_pending{false};
std::atomic<bool> correction_unconfirmed{false};
std::atomic<bool> correction_apply_inflight{false};
std::atomic<bool> corrected_format{false};
std::atomic<bool> uncommissioned{false};
std::atomic<bool> image_compatible{true};
std::atomic<bool> finish_allowed{false},finish_submitted{false};
std::atomic<bool> finish_result_allowed{true};
std::atomic<bool> finish_uncertain{false};
std::atomic<bool> apply_allowed{false},apply_submitted{false},mock_record_ready{false};
std::mutex mock_record_mutex;
meter_record_t mock_record{},queued_record{};
meter_record_t checkpoint_record{};
class Store final : public device_storage::KeyValueStore {
public:
    device_storage::Result get(const std::string& key,std::vector<uint8_t>* out) const override {
        std::lock_guard<std::mutex> guard(mutex);const auto found=values.find(key);
        if(found==values.end())return device_storage::Result::NotFound;
        *out=found->second;return device_storage::Result::Ok;
    }
    device_storage::Result put(const std::string& key,const std::vector<uint8_t>& value) override {
        std::lock_guard<std::mutex> guard(mutex);if(key=="ota_audit"&&fail_audit)return device_storage::Result::Failed;values[key]=value;
        return key=="restart_ckpt"&&metadata_failure ? device_storage::Result::Failed : device_storage::Result::Ok;
    }
    device_storage::Result erase(const std::string& key) override {
        std::lock_guard<std::mutex> guard(mutex);return values.erase(key) ? device_storage::Result::Ok : device_storage::Result::NotFound;
    }
private:
    mutable std::mutex mutex;
    std::map<std::string,std::vector<uint8_t>> values;
} store;
event_journal::MemoryStorage event_flash;
std::atomic<bool> block_history{false},history_block_entered{false};
class Flash final : public event_journal::Storage {
public:
    size_t size() const override { return event_flash.size(); }
    event_journal::Result read(size_t offset,void* data,size_t size) const override {
        if(block_history){history_block_entered=true;while(block_history)std::this_thread::sleep_for(1ms);}
        return event_flash.read(offset,data,size);
    }
    event_journal::Result write(size_t offset,const void* data,size_t size) override { return event_flash.write(offset,data,size); }
    event_journal::Result erase(size_t offset,size_t size) override { return event_flash.erase(offset,size); }
} flash;
event_journal::Store event_store(flash);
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
event_journal::Store& meter_event_store() { return event_store; }
bool meter_image_target_compatible(uint8_t) { return image_compatible; }
extern "C" void meter_network_snapshot(meter_network_snapshot_t* out) { *out={};out->started=true;out->ap_active=true;out->connected=network_connected;out->intentional_reconnect=network_intentional; }
extern "C" uint32_t meter_network_hold() { unsigned zero=0,token=next_hold++;return holds.compare_exchange_strong(zero,token) ? token : 0; }
extern "C" void meter_network_release_hold(uint32_t token) { unsigned expected=token;assert(holds.compare_exchange_strong(expected,0)); }
extern "C" bool meter_network_begin_background() { return holds==0; }
extern "C" void meter_network_end_background() {}
extern "C" void meter_network_set_poll_observer(meter_network_poll_observer_t) {}
extern "C" void meter_state_snapshot(meter_snapshot_t* out) {
    *out={};out->write_allowed=counter_ready&&!uncommissioned;
    out->absolute_valid=!correction_pending&&!uncommissioned&&counter_ready;
    if(mock_record_ready){std::lock_guard<std::mutex> lock(mock_record_mutex);out->record=mock_record;}
    else {
        auto& r=out->record;r.record_version=corrected_format ? METER_RECORD_VERSION_CORRECTION : METER_RECORD_VERSION_LEGACY;
        r.initial_mwh=r.current_mwh=1000;r.impulses_per_kwh=1600;r.generation=7;
        out->saved_generation=7;
        strcpy(r.device_id,"meter-main");strcpy(r.meter_id,"main");strcpy(r.counter_epoch,"33333333333333333333333333333333");
        if(uncommissioned){r.generation=0;r.initial_mwh=r.current_mwh=0;r.counter_epoch[0]=0;out->saved_generation=0;}
    }
    if(correction_pending&&!mock_record_ready){
        auto& r=out->record;r.record_version=METER_RECORD_VERSION_CORRECTION;
        r.initial_mwh=r.current_mwh=1000;r.impulses_per_kwh=1600;
        strcpy(r.device_id,"meter-main");strcpy(r.meter_id,"main");strcpy(r.counter_epoch,"11111111111111111111111111111111");
        auto& e=r.correction;e.revision=e.boot_sequence=1;e.pending=true;e.install_unconfirmed=correction_unconfirmed;e.kind=METER_CORRECTION_READING;
        e.requested_mwh=1000;e.previous_k=e.requested_k=1600;
        strcpy(e.operation_id,"22222222222222222222222222222222");strcpy(e.previous_epoch,"33333333333333333333333333333333");
        strcpy(e.origin_boot_id,"44444444444444444444444444444444");
    }
    strcpy(out->storage_state,uncommissioned ? "UNCOMMISSIONED" : counter_ready ? "READY" : "READ_ERROR");
}
extern "C" esp_err_t meter_storage_begin_correction(const meter_snapshot_t*,const meter_record_t* candidate,uint32_t* ticket) {
    assert(paused);{std::lock_guard<std::mutex> lock(mock_record_mutex);queued_record=*candidate;}
    apply_submitted=true;*ticket=2;return ESP_OK;
}
extern "C" esp_err_t meter_storage_finish_correction(uint64_t revision,const char* operation_id,uint32_t* ticket) {
    assert(revision==1);
    if(mock_record_ready){std::lock_guard<std::mutex> lock(mock_record_mutex);assert(!strcmp(operation_id,mock_record.correction.operation_id));}
    else assert(!strcmp(operation_id,"22222222222222222222222222222222"));
    if(!finish_allowed)return ESP_ERR_INVALID_STATE;
    finish_submitted=true;*ticket=1;return ESP_OK;
}
extern "C" esp_err_t meter_storage_finish_uncertain_correction(uint64_t revision,const char* operation_id,uint32_t* ticket) {
    assert(revision==1&&!strcmp(operation_id,"22222222222222222222222222222222"));
    if(!finish_allowed)return ESP_ERR_INVALID_STATE;
    finish_uncertain=true;finish_submitted=true;*ticket=1;return ESP_OK;
}
extern "C" bool meter_storage_take_correction_result(uint32_t ticket,esp_err_t* result) {
    if(ticket==2&&apply_submitted&&apply_allowed){
        {std::lock_guard<std::mutex> lock(mock_record_mutex);mock_record=queued_record;mock_record.correction.install_unconfirmed=false;}
        corrected_format=true;correction_pending=true;mock_record_ready=true;uncommissioned=false;apply_submitted=false;*result=ESP_OK;return true;
    }
    if(ticket!=1||!finish_submitted||!finish_result_allowed)return false;
    if(mock_record_ready){std::lock_guard<std::mutex> lock(mock_record_mutex);mock_record.correction.pending=false;}
    correction_pending=false;finish_submitted=false;*result=ESP_OK;return true;
}
extern "C" bool meter_storage_correction_apply_in_flight() { return correction_apply_inflight||apply_submitted; }
extern "C" const char* meter_boot_id() { return "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"; }
extern "C" const char* meter_mode() { return "test"; }
extern "C" esp_err_t pulse_counter_pause_for_restart(uint32_t,uint32_t* ticket) { assert(!paused.exchange(true));*ticket=41;return ESP_OK; }
extern "C" void pulse_counter_resume_after_failed_restart(uint32_t ticket) { assert(ticket==41&&paused.exchange(false)); }
extern "C" void pulse_counter_snapshot(pulse_counter_snapshot_t* out) { *out={};out->restart_cutoff_us=1000; }
extern "C" esp_err_t meter_storage_checkpoint_for_restart(uint32_t,meter_record_t* out,uint32_t* ticket) {
    assert(paused);*ticket=0;if(counter_failure)return ESP_ERR_INVALID_STATE;
    sealed=true;*ticket=51;*out={};out->pulse_total=100;out->generation=8;out->current_mwh=62500;out->impulses_per_kwh=1600;
    strcpy(out->device_id,"meter-main");strcpy(out->meter_id,"main");strcpy(out->counter_epoch,"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    if(correction_pending){meter_snapshot_t state;meter_state_snapshot(&state);*out=state.record;}
    checkpoint_record=*out;return ESP_OK;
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
extern "C" void esp_fill_random(void* out,size_t size) { std::memset(out,7,size); }
extern "C" int mbedtls_sha256(const unsigned char* input,size_t size,unsigned char output[32],int is224) { return !is224&&SHA256(input,size,output) ? 0 : -1; }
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
extern "C" esp_reset_reason_t esp_reset_reason() { return ESP_RST_POWERON; }
extern "C" const esp_app_desc_t* esp_app_get_description() { static const esp_app_desc_t version{"test",{}};return &version; }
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
    if(scenario=="uncommissioned"||scenario.compare(0,11,"commission_")==0)uncommissioned=true;
    if(scenario=="empty_baseline_commission"||scenario=="empty_baseline_stale"){uncommissioned=true;metadata_missing=true;}
    if(scenario=="empty_baseline_undefined"){uncommissioned=true;running_state=ESP_OTA_IMG_UNDEFINED;}
    if(scenario=="commission_undefined")metadata_missing=true;
    if(scenario=="commission_new")running_state=ESP_OTA_IMG_NEW;
    if(scenario=="commission_invalid")running_state=ESP_OTA_IMG_INVALID;
    if(scenario=="commission_aborted")running_state=ESP_OTA_IMG_ABORTED;
    if(scenario=="commission_pending")running_state=ESP_OTA_IMG_PENDING_VERIFY;
    if(scenario=="correction_pending"){corrected_format=true;correction_pending=true;}
    if(scenario=="pending_history_corrupt"){corrected_format=true;correction_pending=true;event_flash.corrupt_byte(event_journal::kDataOffset);}
    if(scenario=="pending_history_conflict"){
        corrected_format=true;correction_pending=true;
        assert(event_store.initialize()==event_journal::Result::Ok);
        meter_snapshot_t state;meter_state_snapshot(&state);state.record.correction.cutoff_uptime_us=1000;
        assert(meter::persist_correction_event(event_store,state.record)==meter::CorrectionAuditResult::Ok);
    }
    if(scenario=="unconfirmed_history_corrupt"){corrected_format=true;correction_pending=true;correction_unconfirmed=true;event_flash.corrupt_byte(event_journal::kDataOffset);}
    if(scenario=="unconfirmed_pending_boot"){corrected_format=true;correction_pending=true;correction_unconfirmed=true;running_state=ESP_OTA_IMG_PENDING_VERIFY;event_flash.corrupt_byte(event_journal::kDataOffset);}
    if(scenario=="correction_unconfirmed"){corrected_format=true;correction_pending=true;correction_unconfirmed=true;finish_allowed=true;}
    if(scenario=="correction_transient_install"){corrected_format=true;correction_pending=true;correction_unconfirmed=true;correction_apply_inflight=true;finish_allowed=true;}
    if(scenario=="correction_recovery"){corrected_format=true;correction_pending=true;finish_allowed=true;}
    if(scenario=="correction_finish_inflight"){corrected_format=true;correction_pending=true;finish_allowed=true;finish_result_allowed=false;}
    if(scenario=="correction_format_upgrade")corrected_format=true;
    if(scenario=="history_slow_pending"){running_state=ESP_OTA_IMG_PENDING_VERIFY;block_history=true;}
    if(scenario=="history_network"||scenario=="runtime_correction_pending")network_connected=true;
    if(scenario=="history_pending_recovery"||scenario=="history_interrupted_recovery"||scenario=="both_audits_failed_recovery"){
        device_ota::KvJournalStorage storage(store,"ota_attempt");device_ota::JournalFaultLatch latch;
        device_ota::Journal journal(storage,latch,{0x1d0000,0x10,0x11});
        device_ota::JournalEntry entry;entry.phase=device_ota::JournalPhase::SelectionAttempted;
        entry.attempt_id=5;entry.image_size=64;entry.target_subtype=0x11;
        device_ota::AuditFaultLatch audit_latch;device_ota::KvAudit old_audit(store,audit_latch,"ota_audit");
        assert(journal.save(entry)==device_ota::StorageResult::Ok&&old_audit.prepared(entry,1));
    }
    if(scenario=="both_audits_failed_recovery"){fail_audit=true;event_flash.corrupt_byte(event_journal::kDataOffset);}
    if(scenario=="history_corrupt")event_flash.corrupt_byte(event_journal::kDataOffset);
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
    if(scenario=="empty_baseline_commission"||scenario=="empty_baseline_undefined"||scenario=="empty_baseline_stale"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return meter_event_history_ready();}));
        assert(!meter_ota_port());
        assert(wait_for([]{auto* status=cJSON_Parse(meter_ota_status_json().c_str());assert(status);const bool ready=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(status,"can_confirm_baseline"));cJSON_Delete(status);return ready;}));
        if(scenario=="empty_baseline_stale"){
            uncommissioned=false;counter_ready=false;
            assert(!meter_ota_confirm_baseline()&&!meter_ota_port()&&metadata_missing);
            fake_runtime::stop();return 0;
        }
        assert(meter_ota_confirm_baseline());assert(wait_for([]{return idle();}));
        assert(!meter_ota_port()&&running_state==ESP_OTA_IMG_VALID);
        meter_correction_request_t request{};
        request.kind=METER_CORRECTION_COMMISSION;request.requested_mwh=1000;request.requested_k=1600;
        strcpy(request.expected_boot_id,"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
        assert(meter::correction_operation_id("meter-main","main",request,request.operation_id));
        assert(meter_correction_submit(&request)==METER_CORRECTION_NEW);
        apply_allowed=true;finish_allowed=true;
        assert(wait_for([]{return mock_record_ready&&!correction_pending&&!holds;}));
        meter_snapshot_t state;meter_state_snapshot(&state);assert(state.absolute_valid);
        fake_runtime::stop();return 0;
    }
    if(scenario=="unconfirmed_pending_boot"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        std::this_thread::sleep_for(100ms);
        assert(running_state==ESP_OTA_IMG_PENDING_VERIFY&&!meter_ota_port()&&!restarts);
        fake_runtime::advance_ms(120000);
        assert(wait_for([]{return rollbacks==1&&restarts==1;}));
        fake_runtime::stop();return 0;
    }
    if(scenario=="pending_history_conflict"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return meter_correction_recovery_failed();}));
        assert(correction_pending&&!holds);
        assert(upload().status==202&&wait_for([]{return restarts==1;}));
        assert(checkpoint_record.correction.pending&&!checkpoint_record.correction.install_unconfirmed);
        fake_runtime::stop();return 0;
    }
    if(scenario=="both_audits_failed_recovery"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        meter_ota_poll();
        device_ota::KvJournalStorage storage(store,"ota_attempt");device_ota::JournalFaultLatch latch;
        device_ota::Journal journal(storage,latch,{0x1d0000,0x10,0x11});device_ota::JournalEntry entry;
        assert(wait_for([&]{return journal.load(&entry)==device_ota::StorageResult::NotFound;}));
        auto* status=cJSON_Parse(meter_ota_status_json().c_str());assert(status);
        assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(status,"audit_degraded")));cJSON_Delete(status);
        assert(!restarts&&!selections&&!rollbacks);
        fake_runtime::stop();return 0;
    }
    if(scenario=="correction_finish_inflight"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return finish_submitted.load();}));
        assert(upload().status==409&&!restarts&&!selections);
        finish_result_allowed=true;
        assert(wait_for([]{return !correction_pending.load()&&idle();}));
        assert(upload().status==202&&wait_for([]{return restarts==1;}));
        fake_runtime::stop();return 0;
    }
    if(scenario=="unconfirmed_history_corrupt"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        std::this_thread::sleep_for(100ms);
        assert(!meter_ota_port()&&!meter_ota_confirm_baseline()&&!restarts&&!selections);
        fake_runtime::stop();return 0;
    }
    if(scenario=="correction_transient_install"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return event_store.ready();}));std::this_thread::sleep_for(50ms);
        assert(!meter_correction_recovery_failed()&&!finish_submitted&&correction_pending);
        correction_unconfirmed=false;correction_apply_inflight=false;
        assert(wait_for([]{return !correction_pending.load()&&meter_event_history_ready();}));
        fake_runtime::stop();return 0;
    }
    if(scenario=="correction_unconfirmed"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return !correction_pending.load()&&meter_event_history_ready();}));
        assert(finish_uncertain&&!meter_correction_recovery_failed()&&!restarts&&!rollbacks);
        event_journal::Page page;assert(event_store.read_after({},8,&page)==event_journal::Result::Ok&&!page.events.empty());
        meter::CorrectionEvent event;assert(meter::decode_correction_event(page.events.front(),&event)&&event.uncertain);
        fake_runtime::stop();return 0;
    }
    if(scenario=="correction_recovery"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return !correction_pending.load()&&meter_event_history_ready();}));
        event_journal::Page page;
        assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()>=2;}));
        unsigned corrections=0;
        for(const auto& record:page.events){meter::CorrectionEvent decoded;
            if(meter::decode_correction_event(record,&decoded))++corrections;}
        assert(corrections==1&&!restarts&&!rollbacks);
        fake_runtime::stop();return 0;
    }
    if(scenario=="uncommissioned"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return meter_event_history_ready();}));
        assert(!meter_ota_port()&&!restarts&&!rollbacks);
        uncommissioned=false;
        assert(wait_for([]{return meter_ota_port()!=nullptr;}));
        fake_runtime::stop();return 0;
    }
    if(scenario=="commission_submit"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return meter_event_history_ready();}));
        assert(!meter_ota_port());
        meter_correction_request_t request{};
        request.kind=METER_CORRECTION_COMMISSION;request.requested_mwh=12567500000ULL;request.requested_k=1600;
        strcpy(request.expected_boot_id,"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
        assert(meter::correction_operation_id("meter-main","main",request,request.operation_id));
        assert(meter_correction_submit(&request)==METER_CORRECTION_NEW);
        assert(meter_correction_submit(&request)==METER_CORRECTION_REPLAY_PENDING);
        apply_allowed=true;finish_allowed=true;
        assert(wait_for([]{return mock_record_ready&&!correction_pending&&!holds;}));
        assert(meter_correction_submit(&request)==METER_CORRECTION_REPLAY_COMPLETE);
        event_journal::Page page;assert(event_store.read_after({},8,&page)==event_journal::Result::Ok);
        unsigned commissions=0;
        for(const auto& record:page.events){meter::CorrectionEvent decoded;
            if(meter::decode_correction_event(record,&decoded)&&decoded.kind==METER_CORRECTION_COMMISSION)++commissions;}
        assert(commissions==1&&!restarts&&!rollbacks&&!paused&&!sealed);
        fake_runtime::stop();return 0;
    }
    if(scenario.compare(0,11,"commission_")==0){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return meter_event_history_ready();}));
        meter_correction_request_t request{};
        request.kind=METER_CORRECTION_COMMISSION;request.requested_mwh=1000;request.requested_k=1600;
        strcpy(request.expected_boot_id,"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
        assert(meter::correction_operation_id("meter-main","main",request,request.operation_id));
        assert(meter_correction_submit(&request)==METER_CORRECTION_UNAVAILABLE);
        assert(!mock_record_ready&&!apply_submitted&&!holds&&!paused&&!sealed&&!selections);
        if(scenario=="commission_pending"){
            meter_ota_fail();fake_runtime::advance_ms(1000);
            assert(wait_for([]{return rollbacks==1;}));
        }
        fake_runtime::stop();return 0;
    }
    if(scenario=="correction_format_upgrade"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return meter_event_history_ready();}));
        image_compatible=false;
        assert(upload().status==400);assert(wait_for([]{return idle();}));
        assert(!restarts&&!selections&&!holds&&!paused&&!sealed);
        image_compatible=true;assert(upload().status==202);assert(wait_for([]{return restarts==1;}));
        fake_runtime::stop();return 0;
    }
    if(scenario=="correction_pending"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return event_store.ready();}));
        assert(!meter_event_history_ready());
        event_journal::Page before;
        assert(wait_for([&]{return event_store.read_after({},8,&before)==event_journal::Result::Ok&&before.events.size()==1;}));
        meter::CorrectionEvent correction;assert(meter::decode_correction_event(before.events[0],&correction));
        assert(meter_ota_port()&&!restarts&&!rollbacks);
        correction_pending=false;
        assert(wait_for([]{return meter_event_history_ready();}));
        event_journal::Page page;
        assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==2;}));
        fake_runtime::stop();return 0;
    }
    if(scenario=="pending_history_corrupt"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return meter_ota_port()!=nullptr;}));
        assert(upload().status==202);
        assert(wait_for([]{return restarts==1;}));
        assert(checkpoint_record.record_version==METER_RECORD_VERSION_CORRECTION&&checkpoint_record.correction.pending);
        assert(!std::strcmp(checkpoint_record.correction.operation_id,"22222222222222222222222222222222"));
        uint8_t byte=0xff;assert(event_flash.read(event_journal::kDataOffset,&byte,1)==event_journal::Result::Ok&&byte!=0xff);
        fake_runtime::stop();return 0;
    }
    if(scenario=="history_slow_pending"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return history_block_entered.load();}));
        const bool confirmed=wait_for([]{return running_state==ESP_OTA_IMG_VALID;});
        block_history=false;
        assert(confirmed&&!rollbacks&&!restarts);
        fake_runtime::stop();return 0;
    }
    if(scenario=="history_corrupt"){
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        std::this_thread::sleep_for(200ms);
        assert(meter_ota_port()&&!restarts&&!rollbacks);
        assert(upload().status==202);
        assert(wait_for([]{return restarts==1;}));
        uint8_t byte=0xff;assert(event_flash.read(event_journal::kDataOffset,&byte,1)==event_journal::Result::Ok&&byte!=0xff);
        fake_runtime::stop();return 0;
    }
    if(scenario=="rollback"){
        meter_ota_fail();assert(wait_for([]{return restarts==1;}));assert(rollbacks==1&&!holds&&!paused&&!sealed);
    }else{
        if(scenario=="baseline")assert(!meter_ota_confirm_baseline()&&!holds);
        meter_ota_ready(METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB);
        assert(wait_for([]{return meter_event_history_ready();}));
        if(scenario=="history_startup"){
            event_journal::Page page;
            assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&!page.events.empty();}));
            const auto event=event_journal::decode_event(page.events.front());
            assert(event.event_code==static_cast<uint16_t>(event_journal::CommonEvent::Startup));
            assert(event.reason_code==ESP_RST_POWERON);
            std::this_thread::sleep_for(50ms);
            assert(event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==1);
            fake_runtime::stop();return 0;
        }
        if(scenario=="correction_submit"){
            meter_correction_request_t request{};
            request.kind=METER_CORRECTION_READING;request.requested_mwh=5000;request.requested_k=1600;
            strcpy(request.expected_epoch,"33333333333333333333333333333333");
            strcpy(request.expected_boot_id,"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
            assert(meter::correction_operation_id("meter-main","main",request,request.operation_id));
            assert(meter_correction_submit(&request)==METER_CORRECTION_NEW);
            assert(meter_correction_submit(&request)==METER_CORRECTION_REPLAY_PENDING);
            assert(upload().status==409&&!restarts&&!selections);
            apply_allowed=true;finish_allowed=true;
            assert(wait_for([]{return mock_record_ready&&!correction_pending&&!holds;}));
            assert(meter_correction_submit(&request)==METER_CORRECTION_REPLAY_COMPLETE);
            event_journal::Page page;assert(event_store.read_after({},8,&page)==event_journal::Result::Ok);
            unsigned corrections=0;
            for(const auto& record:page.events){meter::CorrectionEvent decoded;
                if(meter::decode_correction_event(record,&decoded))++corrections;}
            assert(corrections==1&&!restarts&&!rollbacks&&!paused&&!sealed);
            fake_runtime::stop();return 0;
        }
        if(scenario=="correction_runtime_audit_failure"){
            event_journal::Page page;
            assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==1;}));
            meter_correction_request_t request{};
            request.kind=METER_CORRECTION_READING;request.requested_mwh=5000;request.requested_k=1600;
            strcpy(request.expected_epoch,"33333333333333333333333333333333");
            strcpy(request.expected_boot_id,"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
            assert(meter::correction_operation_id("meter-main","main",request,request.operation_id));
            assert(meter_correction_submit(&request)==METER_CORRECTION_NEW);
            event_flash.fail_next_append();apply_allowed=true;
            assert(wait_for([]{return mock_record_ready&&correction_pending&&!holds;}));
            meter_snapshot_t state;meter_state_snapshot(&state);
            assert(!state.absolute_valid&&!state.record.correction.install_unconfirmed);
            assert(upload().status==202&&wait_for([]{return restarts==1;}));
            assert(checkpoint_record.correction.pending&&!strcmp(checkpoint_record.correction.operation_id,request.operation_id));
            fake_runtime::stop();return 0;
        }
        if(scenario=="history_network"){
            event_journal::Page page;
            assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&!page.events.empty();}));
            network_intentional=true;network_connected=false;
            fake_runtime::advance_ms(15000);std::this_thread::sleep_for(100ms);
            assert(event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==1);
            network_intentional=false;
            fake_runtime::advance_ms(1100);std::this_thread::sleep_for(100ms);
            fake_runtime::advance_ms(11000);
            assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==2;}));
            assert(event_journal::decode_event(page.events[1]).event_code==static_cast<uint16_t>(event_journal::CommonEvent::NetworkLost));
            network_connected=true;
            fake_runtime::advance_ms(1100);std::this_thread::sleep_for(100ms);
            fake_runtime::advance_ms(61000);
            assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==3;}));
            assert(event_journal::decode_event(page.events[2]).event_code==static_cast<uint16_t>(event_journal::CommonEvent::NetworkRestored));
            fake_runtime::stop();return 0;
        }
        if(scenario=="runtime_correction_pending"){
            event_journal::Page page;
            assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==1;}));
            corrected_format=true;correction_pending=true;network_connected=false;
            fake_runtime::advance_ms(1100);std::this_thread::sleep_for(100ms);
            fake_runtime::advance_ms(11000);std::this_thread::sleep_for(100ms);
            assert(event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==2);
            meter::CorrectionEvent correction;assert(meter::decode_correction_event(page.events[1],&correction));
            correction_pending=false;
            assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==3;}));
            assert(event_journal::decode_event(page.events[2]).event_code==static_cast<uint16_t>(event_journal::CommonEvent::NetworkLost));
            fake_runtime::stop();return 0;
        }
        if(scenario=="history_write_failure"){
            event_journal::Page page;
            assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&!page.events.empty();}));
            event_flash.fail_next_append();
            const auto response=upload();
            assert(response.status==202);
            auto* status=cJSON_Parse(meter_ota_status_json().c_str());assert(status);
            assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(status,"audit_degraded")));cJSON_Delete(status);
            assert(wait_for([]{return restarts==1;}));
            assert(selections==1&&!rollbacks);
            fake_runtime::stop();return 0;
        }
        if(scenario=="incompatible_image"){
            image_compatible=false;
            const auto response=upload();assert(response.status==400);
            assert(wait_for([]{return idle();}));
            device_ota::KvJournalStorage storage(store,"ota_attempt");device_ota::JournalFaultLatch latch;
            device_ota::Journal journal(storage,latch,{0x1d0000,0x10,0x11});device_ota::JournalEntry entry;
            assert(journal.load(&entry)==device_ota::StorageResult::NotFound);
            assert(!restarts&&!selections&&!holds&&!paused&&!sealed);
            image_compatible=true;assert(upload().status==202);assert(wait_for([]{return restarts==1;}));
            fake_runtime::stop();return 0;
        }
        if(scenario=="history_pending_recovery"){
            meter_ota_poll();
            device_ota::KvJournalStorage storage(store,"ota_attempt");device_ota::JournalFaultLatch latch;
            device_ota::Journal journal(storage,latch,{0x1d0000,0x10,0x11});device_ota::JournalEntry entry;
            assert(wait_for([&]{return journal.load(&entry)==device_ota::StorageResult::NotFound;}));
            event_journal::Page page;assert(event_store.read_after({},8,&page)==event_journal::Result::Ok);
            unsigned prepared=0,unconfirmed=0;
            for(const auto& record:page.events){const auto event=event_journal::decode_event(record);
                prepared+=event.event_code==static_cast<uint16_t>(event_journal::CommonEvent::OtaPrepared);
                unconfirmed+=event.event_code==static_cast<uint16_t>(event_journal::CommonEvent::OtaRecoveryUnconfirmed);}
            assert(prepared==1&&unconfirmed==1);
            device_ota::AuditFaultLatch audit_latch;device_ota::KvAudit old_audit(store,audit_latch,"ota_audit");
            device_ota::AuditSnapshot snapshot;
            assert(old_audit.snapshot(&snapshot)==device_storage::Result::Ok&&snapshot.recovery_unconfirmed);
            fake_runtime::stop();return 0;
        }
        if(scenario=="history_interrupted_recovery"){
            event_journal::Page page;
            assert(wait_for([&]{return event_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==2;}));
            event_flash.fail_next_append();meter_ota_poll();
            device_ota::KvJournalStorage storage(store,"ota_attempt");device_ota::JournalFaultLatch latch;
            device_ota::Journal journal(storage,latch,{0x1d0000,0x10,0x11});device_ota::JournalEntry entry;
            assert(journal.load(&entry)==device_ota::StorageResult::NotFound&&!meter_event_history_ready());
            device_ota::AuditFaultLatch audit_latch;device_ota::KvAudit old_audit(store,audit_latch,"ota_audit");
            device_ota::AuditSnapshot snapshot;
            assert(old_audit.snapshot(&snapshot)==device_storage::Result::Ok&&snapshot.recovery_unconfirmed);
            assert(device_ota::reconcile(journal,old_audit,0x10,0x10,device_ota::BootState::Unknown,1)==device_ota::RecoveryResult::None);
            event_journal::Store recovered_store(flash);device_ota::JournalAudit recovered_audit(recovered_store);
            device_ota::MirroredJournalAudit recovered_mirror(old_audit,recovered_audit);
            meter::EventHistory recovered(recovered_store,recovered_mirror);
            assert(recovered.initialize()&&recovered.initialize());
            assert(recovered_store.read_after({},8,&page)==event_journal::Result::Ok);
            unsigned prepared=0,unconfirmed=0;
            for(const auto& record:page.events){const auto event=event_journal::decode_event(record);
                prepared+=event.event_code==static_cast<uint16_t>(event_journal::CommonEvent::OtaPrepared);
                unconfirmed+=event.event_code==static_cast<uint16_t>(event_journal::CommonEvent::OtaRecoveryUnconfirmed);}
            assert(prepared==1&&unconfirmed==1);
            fake_runtime::stop();return 0;
        }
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
