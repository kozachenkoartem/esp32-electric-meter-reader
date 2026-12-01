#include "meter_ota.h"
#include "meter_ota.hpp"
#include "meter_checkpoint.hpp"
#include "meter_network.h"
#include "meter_config_store.hpp"
extern "C" {
#include "meter_state.h"
#include "bench_generator.h"
}
#include "device_ota/boot_guard_esp.hpp"
#include "device_ota/kv_audit.hpp"
#include "device_ota/kv_storage.hpp"
#include "device_ota/recovery.hpp"
#include "device_ota/target_esp.hpp"
#include "device_web/json.hpp"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <atomic>
#include <cstring>
#include <mutex>
#include <new>

namespace {
constexpr auto kSlotBytes=0x1d0000U;
constexpr device_ota::JournalPolicy kPolicy{kSlotBytes,0x10,0x11};
constexpr uint32_t kRequired=METER_OTA_CAPTURE|METER_OTA_STORAGE|METER_OTA_AUTH|METER_OTA_NETWORK|METER_OTA_WEB;
constexpr auto kBootDeadlineMs=60000U;
constexpr auto kResponseMs=30000U;
constexpr auto kDrainMs=1000U;
constexpr auto kPollMs=10U;
constexpr auto kRecoveryMs=5000U;
constexpr auto kStackBytes=8192U;
constexpr auto kPriority=4U;
uint64_t now_ms() { return static_cast<uint64_t>(esp_timer_get_time()/1000); }
enum class Phase { Idle,Upload,Prepared,Finalized,Cancel,Releasing,Forward,Blocked };

bool counter_ready()
{
    meter_snapshot_t state;
    meter_state_snapshot(&state);
    return state.write_allowed&&std::strcmp(state.storage_state,"READY")==0;
}

struct Service {
    device_storage::KeyValueStore& storage=meter_config_store();
    device_ota::KvJournalStorage journal_storage{storage,"ota_attempt"};
    device_ota::JournalFaultLatch journal_latch;
    device_ota::Journal journal{journal_storage,journal_latch,kPolicy};
    device_ota::AuditFaultLatch audit_latch;
    device_ota::KvAudit audit{storage,audit_latch,"ota_audit"};
    meter::RestartCheckpoint checkpoint{storage};
    device_ota::EspBootGuard guard{kRequired,kBootDeadlineMs,rollback,this};
    std::mutex state_mutex,journal_mutex;
    TaskHandle_t task=nullptr;
    Phase phase=Phase::Idle;
    uint32_t generation=0,hold=0;
    bool release_requested=false,cancel_ack=false,response=false,forward_restart=false;
    uint64_t finalized_at=0,response_at=0,next_recovery=0;
    bool initialized=false;

    static bool rollback(void* value) {
        auto& self=*static_cast<Service*>(value);
        // Отказавший образ не может навсегда запретить возврат к исправной прошивке.
        if(!self.checkpoint.prepare_rollback())self.checkpoint.cancel();
        return true;
    }
    void wake() { if(task)xTaskNotifyGive(task); }
    bool busy() { std::lock_guard<std::mutex> lock(state_mutex);return phase!=Phase::Idle&&phase!=Phase::Blocked; }
    uint32_t acquire_upload() {
        uint32_t id;
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            if(!task||phase!=Phase::Idle||checkpoint.blocked()||generation==UINT32_MAX)return 0;
            id=++generation;phase=Phase::Upload;release_requested=cancel_ack=response=forward_restart=false;
        }
        const auto token=meter_network_hold();
        std::lock_guard<std::mutex> lock(state_mutex);
        if(!token){phase=Phase::Idle;return 0;}
        hold=token;return id;
    }
    bool prepare(uint32_t id) {
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            if(generation!=id||phase!=Phase::Upload)return false;
        }
        if(!checkpoint.prepare("ota"))return false;
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            phase=Phase::Prepared;
        }
        wake();return true;
    }
    void cancel(uint32_t id,bool release) {
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            if(!id||id!=generation||phase==Phase::Finalized)return;
            if(phase==Phase::Upload||phase==Phase::Prepared||phase==Phase::Cancel){
                phase=Phase::Cancel;release_requested=release_requested||release;
            }
        }
        wake();
    }
    void finalize(uint32_t id) {
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            if(id!=generation||phase!=Phase::Prepared)return;
            phase=Phase::Finalized;finalized_at=now_ms();
        }
        wake();
    }
    void response_finished(uint32_t id) {
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            if(id!=generation||phase!=Phase::Finalized)return;
            response=true;response_at=now_ms();
        }
        wake();
    }
    static void run(void* value) { static_cast<Service*>(value)->loop(); }
    void loop() {
        for(;;){
            meter_snapshot_t storage_state;
            meter_state_snapshot(&storage_state);
            if(storage_state.write_allowed&&std::strcmp(storage_state.storage_state,"READY")==0)guard.ready(METER_OTA_STORAGE);
            else if(storage_state.storage_state[0]&&std::strcmp(storage_state.storage_state,"RESTORING")&&
                    std::strcmp(storage_state.storage_state,"COMMISSIONING"))guard.fail();
            Phase current;uint32_t id;
            {std::lock_guard<std::mutex> lock(state_mutex);current=phase;id=generation;}
            if(current==Phase::Cancel){
                bool acknowledge;
                {std::lock_guard<std::mutex> lock(state_mutex);acknowledge=!cancel_ack;}
                if(acknowledge){checkpoint.cancel();std::lock_guard<std::mutex> lock(state_mutex);cancel_ack=true;}
                uint32_t token=0;bool finish=false;
                {
                    std::lock_guard<std::mutex> lock(state_mutex);
                    if(generation==id&&cancel_ack&&release_requested){token=hold;hold=0;phase=Phase::Releasing;finish=true;}
                }
                if(finish){
                    if(token)meter_network_release_hold(token);
                    std::lock_guard<std::mutex> lock(state_mutex);
                    phase=checkpoint.blocked() ? Phase::Blocked : Phase::Idle;
                }
            }else if(current==Phase::Forward){
                bool prepared=checkpoint.prepare("forward");
                uint32_t token=prepared ? meter_network_hold() : 0;
                if(!token){
                    checkpoint.cancel();std::lock_guard<std::mutex> lock(state_mutex);
                    phase=checkpoint.blocked() ? Phase::Blocked : Phase::Idle;
                }else{
                    std::lock_guard<std::mutex> lock(state_mutex);
                    hold=token;phase=Phase::Finalized;forward_restart=true;finalized_at=now_ms();
                }
            }else if(current==Phase::Finalized){
                bool restart;
                {
                    std::lock_guard<std::mutex> lock(state_mutex);
                    const auto now=now_ms();
                    restart=forward_restart||(response&&now-response_at>=kDrainMs)||(!response&&now-finalized_at>=kResponseMs);
                }
                // Все отказы сохранения произошли до выбора образа. Здесь нет нового IO.
                if(restart&&checkpoint.ready())esp_restart();
            }
            ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(kPollMs));
        }
    }
    void poll() {
        if(guard.pending()||now_ms()<next_recovery)return;
#if CONFIG_METER_BENCH_ENABLED
        bench_snapshot_t bench;bench_generator_snapshot(&bench);
        if(!bench.finished)return;
#endif
        next_recovery=now_ms()+kRecoveryMs;
        {std::lock_guard<std::mutex> lock(state_mutex);if(phase!=Phase::Idle||checkpoint.blocked())return;}
        if(!meter_network_begin_background())return;
        bool forward=false;
        {
            std::lock_guard<std::mutex> lock(journal_mutex);
            const auto* running=esp_ota_get_running_partition();
            const auto* selected=esp_ota_get_boot_partition();
            device_ota::JournalEntry entry;
            if(running&&selected&&journal.load(&entry)==device_ota::StorageResult::Ok){
                const auto* target=esp_partition_find_first(ESP_PARTITION_TYPE_APP,static_cast<esp_partition_subtype_t>(entry.target_subtype),nullptr);
                esp_ota_img_states_t state=ESP_OTA_IMG_UNDEFINED;
                auto observed=device_ota::BootState::Unknown;
                const auto queried=target ? esp_ota_get_state_partition(target,&state) : ESP_FAIL;
                if(target&&(queried==ESP_OK||queried==ESP_ERR_NOT_FOUND)){
                    if(queried==ESP_OK){
                        if(state==ESP_OTA_IMG_VALID)observed=device_ota::BootState::Valid;
                        else if(state==ESP_OTA_IMG_PENDING_VERIFY)observed=device_ota::BootState::PendingVerification;
                        else if(state==ESP_OTA_IMG_INVALID||state==ESP_OTA_IMG_ABORTED)observed=device_ota::BootState::Invalid;
                    }
                    forward=device_ota::reconcile(journal,audit,running->subtype,selected->subtype,observed,now_ms())==device_ota::RecoveryResult::RestartRequired;
                }
            }
        }
        meter_network_end_background();
        if(forward){
            std::lock_guard<std::mutex> lock(state_mutex);
            if(phase==Phase::Idle&&generation!=UINT32_MAX){++generation;phase=Phase::Forward;release_requested=cancel_ack=response=false;wake();}
        }
    }
};
Service& service() { static Service value;return value; }

class Request final : public device_web::OtaPort {
public:
    explicit Request(Service& value) : svc_(value),lock_(value.journal_mutex,std::defer_lock),target_(value.journal,value.audit) {}
    bool pending_verification() override { return svc_.guard.pending()||!svc_.guard.baseline_ready(); }
    bool acquire_hold() override { id_=svc_.acquire_upload();if(!id_)return false;lock_.lock();return true; }
    void release_hold() override { if(lock_.owns_lock())lock_.unlock();svc_.cancel(id_,true); }
    device_ota::OtaTarget& ota_target() override { return target_; }
    uint64_t now_ms() override { return ::now_ms(); }
    void inhibit(bool) override {}
    bool start_restart() override { return svc_.prepare(id_); }
    void cancel_restart() override { svc_.cancel(id_,false); }
    void finalized() override { svc_.finalize(id_); }
    void response_finished() override { svc_.response_finished(id_); }
private:
    Service& svc_;
    std::unique_lock<std::mutex> lock_;
    device_ota::EspOtaTarget target_;
    uint32_t id_=0;
};
}

extern "C" esp_err_t meter_ota_initialize()
{
    auto& svc=service();
    if(svc.initialized)return ESP_ERR_INVALID_STATE;
    svc.initialized=true;
    if(xTaskCreate(Service::run,"meter_ota",kStackBytes,&svc,kPriority,&svc.task)!=pdPASS){
        svc.guard.fail();
        // Проверка pending-образа нужна даже при отказе запуска координатора.
        svc.guard.start();
        return ESP_ERR_NO_MEM;
    }
    meter_network_set_poll_observer(meter_ota_poll);
    if(!svc.guard.start())return ESP_FAIL;
    return ESP_OK;
}
extern "C" void meter_ota_ready(uint32_t flags) { service().guard.ready(flags); }
extern "C" void meter_ota_fail() { service().guard.fail(); }
extern "C" void meter_ota_poll() { service().poll(); }

std::unique_ptr<device_web::OtaPort> meter_ota_port()
{
    auto& svc=service();
    if(!svc.task||!counter_ready()||svc.checkpoint.blocked()||svc.journal_latch.failed()||svc.audit_latch.failed())return {};
#if CONFIG_METER_BENCH_ENABLED
    bench_snapshot_t bench;bench_generator_snapshot(&bench);
    if(!bench.finished)return {};
#endif
    return std::unique_ptr<device_web::OtaPort>(new(std::nothrow) Request(svc));
}

bool meter_ota_confirm_baseline()
{
    auto& svc=service();
    if(!counter_ready()||!svc.guard.baseline_ready())return false;
    const auto id=svc.acquire_upload();if(!id)return false;
    bool success=false;
    {
        std::lock_guard<std::mutex> lock(svc.journal_mutex);
        const auto* running=esp_ota_get_running_partition();const auto* selected=esp_ota_get_boot_partition();
        esp_ota_img_states_t state=ESP_OTA_IMG_UNDEFINED;
        const auto result=running ? esp_ota_get_state_partition(running,&state) : ESP_FAIL;
        if(running&&(running->subtype==kPolicy.first_subtype||running->subtype==kPolicy.second_subtype)){
            success=result==ESP_OK&&state==ESP_OTA_IMG_VALID;
            if(!success&&running==selected&&(result==ESP_ERR_NOT_FOUND||(result==ESP_OK&&state==ESP_OTA_IMG_UNDEFINED)))
                success=esp_ota_set_boot_partition(running)==ESP_OK&&esp_ota_mark_app_valid_cancel_rollback()==ESP_OK;
        }
        if(success)svc.guard.baseline_confirmed();
    }
    svc.cancel(id,true);return success;
}

std::string meter_ota_status_json()
{
    auto& svc=service();bool busy;
    {std::lock_guard<std::mutex> lock(svc.state_mutex);busy=svc.phase!=Phase::Idle&&svc.phase!=Phase::Blocked;}
    std::lock_guard<std::mutex> lock(svc.journal_mutex);
    device_ota::JournalEntry entry;const auto state=svc.journal.load(&entry);
    const auto* running=esp_ota_get_running_partition();const auto* selected=esp_ota_get_boot_partition();
    const auto* app=esp_app_get_description();
    esp_ota_img_states_t running_state=ESP_OTA_IMG_UNDEFINED;
    const bool valid=running&&esp_ota_get_state_partition(running,&running_state)==ESP_OK&&running_state==ESP_OTA_IMG_VALID;
    device_ota::AuditSnapshot event;const bool audit=svc.audit.snapshot(&event)==device_storage::Result::Ok;
    return "{\"status\":"+device_web::json_quote(state==device_ota::StorageResult::NotFound ? "idle" : state==device_ota::StorageResult::Ok ? "reconciling" : "unavailable")+
        ",\"version\":"+device_web::json_quote(app ? app->version : "unknown")+
        ",\"running\":"+device_web::json_quote(running ? running->label : "unknown")+
        ",\"selected\":"+device_web::json_quote(selected ? selected->label : "unknown")+
        ",\"baseline_ready\":"+(valid ? "true" : "false")+",\"can_confirm_baseline\":"+(svc.guard.baseline_ready()&&counter_ready() ? "true" : "false")+
        ",\"pending_verification\":"+(svc.guard.pending() ? "true" : "false")+",\"in_progress\":"+(busy ? "true" : "false")+
        ",\"restart_blocked\":"+(svc.checkpoint.blocked() ? "true" : "false")+",\"checkpoint\":"+svc.checkpoint.last_json()+
        ",\"audit\":"+(audit ? "{\"attempt_id\":"+device_web::json_quote(std::to_string(event.attempt_id))+
        ",\"prepared\":"+(event.prepared ? "true" : "false")+",\"failed\":"+(event.failed ? "true" : "false")+
        ",\"confirmed\":"+(event.confirmed ? "true" : "false")+",\"recovery_unconfirmed\":"+(event.recovery_unconfirmed ? "true}" : "false}") : std::string("null"))+"}";
}

device_web::OtaUploadConfig meter_ota_upload_config() { return {kSlotBytes,4096,1024,300000,10000}; }
