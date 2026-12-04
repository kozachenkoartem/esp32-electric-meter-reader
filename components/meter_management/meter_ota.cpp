#include "meter_ota.h"
#include "meter_ota.hpp"
#include "meter_checkpoint.hpp"
#include "meter_event_history.hpp"
#include "meter_correction_event.hpp"
#include "meter_correction_id.hpp"
#include "meter_ota_audit.hpp"
#include "meter_checked_ota.hpp"
#include "meter_image_esp.hpp"
#include "meter_network.h"
#include "meter_config_store.hpp"
extern "C" {
#include "meter_state.h"
#include "meter_status.h"
#include "bench_generator.h"
#include "pulse_counter.h"
}
#include "device_ota/boot_guard_esp.hpp"
#include "device_ota/kv_audit.hpp"
#include "device_ota/kv_storage.hpp"
#include "device_ota/recovery.hpp"
#include "device_ota/target_esp.hpp"
#include "device_web/json.hpp"
#include "event_journal/codec.hpp"
#include "event_journal/events.hpp"
#include "event_journal/network_transitions.hpp"
#include "event_journal/publisher.hpp"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <atomic>
#include <cstring>
#include <mutex>
#include <new>
#include <ctime>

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
constexpr auto kCorrectionPauseMs=100U;
#if CONFIG_METER_NETWORK_EVENTS_ENABLED
constexpr auto kNetworkObservationMs=1000U;
#endif
constexpr auto kEventCapacity=8U;
constexpr auto kSystemEventType=uint8_t{6};
constexpr auto kAcceptedEventResult=uint8_t{2};
constexpr auto kDeviceEventSource=uint8_t{3};
using EventPublisher=event_journal::Publisher<event_journal::Record,event_journal::Store,
    event_journal::Page,event_journal::Cursor,event_journal::Result>;
uint64_t now_ms() { return static_cast<uint64_t>(esp_timer_get_time()/1000); }
enum class Phase { Idle,Upload,Prepared,Finalized,Cancel,Releasing,Forward,Correction,Reconcile,Blocked };

bool counter_ready()
{
    meter_snapshot_t state;
    meter_state_snapshot(&state);
    return state.write_allowed&&std::strcmp(state.storage_state,"READY")==0&&
        !(state.record.record_version==METER_RECORD_VERSION_CORRECTION&&
          state.record.correction.pending&&state.record.correction.install_unconfirmed);
}

bool empty_baseline_eligible()
{
    meter_snapshot_t state;meter_state_snapshot(&state);
    if(std::strcmp(state.storage_state,"UNCOMMISSIONED")||state.write_allowed||state.absolute_valid||state.storage_error!=ESP_OK)return false;
    const auto* running=esp_ota_get_running_partition();const auto* selected=esp_ota_get_boot_partition();
    if(!running||running!=selected||(running->subtype!=kPolicy.first_subtype&&running->subtype!=kPolicy.second_subtype))return false;
    esp_ota_img_states_t image_state=ESP_OTA_IMG_UNDEFINED;
    const auto result=esp_ota_get_state_partition(running,&image_state);
    return result==ESP_ERR_NOT_FOUND||(result==ESP_OK&&image_state==ESP_OTA_IMG_UNDEFINED);
}

struct Service {
    device_storage::KeyValueStore& storage=meter_config_store();
    device_ota::KvJournalStorage journal_storage{storage,"ota_attempt"};
    device_ota::JournalFaultLatch journal_latch;
    device_ota::Journal journal{journal_storage,journal_latch,kPolicy};
    device_ota::AuditFaultLatch audit_latch;
    device_ota::KvAudit audit{storage,audit_latch,"ota_audit"};
    device_ota::JournalAudit event_audit{meter_event_store()};
    device_ota::MirroredJournalAudit mirrored_audit{audit,event_audit};
    meter::EventHistory event_history{meter_event_store(),mirrored_audit};
    meter::BestEffortOtaAudit ota_audit{audit,event_audit,meter_event_store()};
    EventPublisher events{meter_event_store(),kEventCapacity};
#if CONFIG_METER_NETWORK_EVENTS_ENABLED
    event_journal::NetworkTransitions network_events{CONFIG_METER_NETWORK_SETTLE_MS,CONFIG_METER_NETWORK_EVENT_INTERVAL_MS};
#endif
    meter::RestartCheckpoint checkpoint{storage};
    device_ota::EspBootGuard guard{kRequired,kBootDeadlineMs,rollback,this};
    std::mutex state_mutex,journal_mutex;
    TaskHandle_t task=nullptr;
    Phase phase=Phase::Idle;
    uint32_t generation=0,hold=0;
    bool release_requested=false,cancel_ack=false,response=false,forward_restart=false;
    uint64_t finalized_at=0,response_at=0,next_recovery=0;
    bool initialized=false,startup_queued=false;
    meter_correction_request_t active_correction{};
    uint32_t correction_apply_ticket=0;
    std::atomic<bool> correction_recovery_failed{false};
    std::atomic<bool> guard_started{false};
    uint32_t correction_finish_ticket=0;
    uint64_t next_correction_recovery=0;
#if CONFIG_METER_NETWORK_EVENTS_ENABLED
    uint64_t next_network_observation=0;
#endif

    void queue_event(event_journal::CommonEvent code,uint16_t reason,const meter_network_snapshot_t& network) {
        event_journal::Event event;
        event.type=kSystemEventType;event.result=kAcceptedEventResult;event.source=kDeviceEventSource;
        event.event_code=static_cast<uint16_t>(code);event.reason_code=reason;event.elapsed_ms=now_ms();
        if(network.clock_synced){const auto utc=std::time(nullptr);if(utc>0)event.timestamp_ms=static_cast<int64_t>(utc)*1000;}
        events.publish(event_journal::encode_event(event));
    }

    static bool rollback(void* value) {
        auto& self=*static_cast<Service*>(value);
        // Отказавший образ не может навсегда запретить возврат к исправной прошивке.
        if(!self.checkpoint.prepare_rollback())self.checkpoint.cancel();
        return true;
    }
    void wake() { if(task)xTaskNotifyGive(task); }
    bool busy() { std::lock_guard<std::mutex> lock(state_mutex);return phase!=Phase::Idle&&phase!=Phase::Blocked; }
    uint32_t acquire_operation(Phase operation) {
        uint32_t id;
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            if(!task||phase!=Phase::Idle||checkpoint.blocked()||generation==UINT32_MAX)return 0;
            id=++generation;phase=operation;release_requested=cancel_ack=response=forward_restart=false;
        }
        const auto token=meter_network_hold();
        std::lock_guard<std::mutex> lock(state_mutex);
        if(!token){phase=Phase::Idle;return 0;}
        hold=token;return id;
    }
    uint32_t acquire_upload() { return acquire_operation(Phase::Upload); }
    void finish_correction(bool blocked) {
        uint32_t token=0;
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            if(phase!=Phase::Correction&&phase!=Phase::Reconcile)return;
            token=hold;hold=0;correction_apply_ticket=0;phase=Phase::Releasing;
        }
        if(token)meter_network_release_hold(token);
        std::lock_guard<std::mutex> lock(state_mutex);
        phase=blocked ? Phase::Blocked : Phase::Idle;
    }
    bool acquire_reconciliation() {
        std::lock_guard<std::mutex> lock(state_mutex);
        if(phase==Phase::Idle){phase=Phase::Reconcile;return true;}
        return phase==Phase::Correction&&!correction_apply_ticket;
    }
    meter_correction_decision_t submit_correction(const meter_correction_request_t* request) {
        if(!request)return METER_CORRECTION_INVALID;
        meter_snapshot_t state;meter_state_snapshot(&state);
        char expected_id[METER_EPOCH_BYTES];
        if(!meter::correction_operation_id(state.record.device_id,state.record.meter_id,*request,expected_id)||
           std::memcmp(expected_id,request->operation_id,METER_EPOCH_BYTES))return METER_CORRECTION_INVALID;
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            if(phase==Phase::Correction){
                if(std::strcmp(active_correction.operation_id,request->operation_id))return METER_CORRECTION_BUSY;
                return active_correction.kind==request->kind&&active_correction.expected_revision==request->expected_revision&&
                    active_correction.requested_mwh==request->requested_mwh&&active_correction.requested_k==request->requested_k&&
                    !std::strcmp(active_correction.expected_epoch,request->expected_epoch)&&
                    !std::strcmp(active_correction.expected_boot_id,request->expected_boot_id) ? METER_CORRECTION_REPLAY_PENDING : METER_CORRECTION_CONFLICT;
            }
        }
        auto decision=meter_correction_classify(&state,request);
        if(decision!=METER_CORRECTION_NEW)return decision;
        if(std::strcmp(request->expected_boot_id,meter_boot_id()))return METER_CORRECTION_CONFLICT;
        const auto* running=esp_ota_get_running_partition();esp_ota_img_states_t image_state=ESP_OTA_IMG_UNDEFINED;
        if(!task||!event_history.ready()||correction_recovery_failed.load()||checkpoint.blocked()||guard.pending()||
           !running||esp_ota_get_state_partition(running,&image_state)!=ESP_OK||image_state!=ESP_OTA_IMG_VALID)
            return METER_CORRECTION_UNAVAILABLE;
#if CONFIG_METER_BENCH_ENABLED
        bench_snapshot_t bench;bench_generator_snapshot(&bench);
        if(!bench.finished)return METER_CORRECTION_BUSY;
#endif
        if(!acquire_operation(Phase::Correction))return METER_CORRECTION_BUSY;
        {std::lock_guard<std::mutex> lock(state_mutex);active_correction=*request;}
        uint32_t receiver=0;
        if(pulse_counter_pause_for_restart(kCorrectionPauseMs,&receiver)!=ESP_OK){finish_correction(false);return METER_CORRECTION_UNAVAILABLE;}
        meter_state_snapshot(&state);
        pulse_counter_snapshot_t capture;pulse_counter_snapshot(&capture);
        uint8_t random[16];esp_fill_random(random,sizeof(random));
        char epoch[METER_EPOCH_BYTES];constexpr char hex[]="0123456789abcdef";
        for(size_t i=0;i<sizeof(random);++i){epoch[i*2]=hex[random[i]>>4];epoch[i*2+1]=hex[random[i]&15];}
        epoch[METER_EPOCH_BYTES-1]=0;
        meter_network_snapshot_t network;meter_network_snapshot(&network);
        const auto utc=network.clock_synced ? std::time(nullptr) : 0;
        const bool time_valid=utc>0&&static_cast<uint64_t>(utc)<=static_cast<uint64_t>(INT64_MAX)/1000;
        meter_record_t candidate;uint32_t ticket=0;
        const bool prepared=meter_correction_make_record(&state,request,epoch,meter_boot_id(),
            capture.restart_cutoff_us>0 ? static_cast<uint64_t>(capture.restart_cutoff_us) : 0,
            time_valid,time_valid ? static_cast<uint64_t>(utc)*1000 : 0,&candidate)&&
            meter_storage_begin_correction(&state,&candidate,&ticket)==ESP_OK;
        pulse_counter_resume_after_failed_restart(receiver);
        if(!prepared){finish_correction(false);return METER_CORRECTION_UNAVAILABLE;}
        {std::lock_guard<std::mutex> lock(state_mutex);correction_apply_ticket=ticket;}
        wake();return METER_CORRECTION_NEW;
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
            uint32_t apply_ticket=0;
            {std::lock_guard<std::mutex> lock(state_mutex);if(phase==Phase::Correction)apply_ticket=correction_apply_ticket;}
            if(apply_ticket){
                esp_err_t apply_result;
                if(meter_storage_take_correction_result(apply_ticket,&apply_result)){
                    {std::lock_guard<std::mutex> lock(state_mutex);correction_apply_ticket=0;}
                    meter_state_snapshot(&storage_state);
                    if(apply_result!=ESP_OK)finish_correction(!storage_state.write_allowed);
                    else next_correction_recovery=0;
                }
            }
            const bool uncommissioned=std::strcmp(storage_state.storage_state,"UNCOMMISSIONED")==0;
            const bool correction_pending=storage_state.record.record_version==METER_RECORD_VERSION_CORRECTION&&storage_state.record.correction.pending;
            if(counter_ready())guard.ready(METER_OTA_STORAGE);
            else if(guard_started.load()&&uncommissioned&&empty_baseline_eligible())guard.ready(METER_OTA_STORAGE);
            else if(storage_state.storage_state[0]&&std::strcmp(storage_state.storage_state,"RESTORING")&&
                    std::strcmp(storage_state.storage_state,"COMMISSIONING")&&
                    (std::strcmp(storage_state.storage_state,"READY")||!storage_state.write_allowed)&&!uncommissioned)guard.fail();
            if(uncommissioned||(storage_state.write_allowed&&std::strcmp(storage_state.storage_state,"READY")==0)){
                std::unique_lock<std::mutex> lock(journal_mutex,std::try_to_lock);
                if(lock.owns_lock()){
                    bool allowed;
                    {std::lock_guard<std::mutex> state_lock(state_mutex);allowed=phase==Phase::Idle||phase==Phase::Correction||phase==Phase::Reconcile||phase==Phase::Blocked;}
                    if(allowed){
                        if(correction_pending)event_history.prepare_store();
                        else event_history.initialize();
                    }
                }
            }
            bool correction_result_taken=false;
            if(correction_finish_ticket){
                esp_err_t result;
                if(meter_storage_take_correction_result(correction_finish_ticket,&result)){
                    correction_finish_ticket=0;correction_result_taken=true;
                    if(result!=ESP_OK){correction_recovery_failed.store(true);finish_correction(true);}
                    else finish_correction(false);
                }
            }
            bool correction_recoverable=correction_pending&&!storage_state.record.correction.install_unconfirmed;
            if(correction_pending&&storage_state.record.correction.install_unconfirmed&&!meter_storage_correction_apply_in_flight()){
                meter_snapshot_t refreshed;meter_state_snapshot(&refreshed);
                if(refreshed.record.record_version==METER_RECORD_VERSION_CORRECTION&&refreshed.record.correction.pending&&
                    refreshed.record.correction.install_unconfirmed&&!meter_storage_correction_apply_in_flight()&&
                    !std::strcmp(refreshed.record.correction.operation_id,storage_state.record.correction.operation_id)){
                    storage_state=refreshed;correction_recoverable=true;
                }
            }
            if(correction_recoverable&&!correction_result_taken&&!correction_finish_ticket&&
               !correction_recovery_failed.load()&&storage_state.write_allowed&&now_ms()>=next_correction_recovery&&
               !meter_storage_correction_apply_in_flight()&&acquire_reconciliation()){
                next_correction_recovery=now_ms()+kRecoveryMs;
                std::unique_lock<std::mutex> lock(journal_mutex,std::try_to_lock);
                bool release=true,conflict=false;
                if(lock.owns_lock()&&event_history.prepare_store()){
                    const auto result=meter::persist_correction_event(meter_event_store(),storage_state.record);
                    if(result==meter::CorrectionAuditResult::Conflict)conflict=true;
                    else if(result==meter::CorrectionAuditResult::Ok){
                        uint32_t ticket=0;
                        const auto finish=storage_state.record.correction.install_unconfirmed ? meter_storage_finish_uncertain_correction : meter_storage_finish_correction;
                        if(finish(storage_state.record.correction.revision,storage_state.record.correction.operation_id,&ticket)==ESP_OK){
                            correction_finish_ticket=ticket;release=false;
                        }
                    }
                }
                if(lock.owns_lock())lock.unlock();
                if(conflict)correction_recovery_failed.store(true);
                if(release)finish_correction(false);
            }
            if(event_history.ready()){
                meter_network_snapshot_t network;meter_network_snapshot(&network);
                if(!startup_queued){queue_event(event_journal::CommonEvent::Startup,static_cast<uint16_t>(esp_reset_reason()),network);startup_queued=true;}
#if CONFIG_METER_NETWORK_EVENTS_ENABLED
                const auto now=now_ms();
                if(network.started&&now>=next_network_observation){
                    next_network_observation=now+kNetworkObservationMs;
                    const auto transition=network_events.observe(network.connected,network.intentional_reconnect,now);
                    if(transition==event_journal::NetworkTransition::Lost)queue_event(event_journal::CommonEvent::NetworkLost,0,network);
                    else if(transition==event_journal::NetworkTransition::Restored)queue_event(event_journal::CommonEvent::NetworkRestored,0,network);
                }
#endif
            }
            Phase current;uint32_t id;
            {std::lock_guard<std::mutex> lock(state_mutex);current=phase;id=generation;}
            if(current==Phase::Idle&&event_history.ready()&&!correction_pending)events.drain(1);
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
        if(!counter_ready()||guard.pending()||now_ms()<next_recovery)return;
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
                    forward=device_ota::reconcile(journal,ota_audit,running->subtype,selected->subtype,observed,now_ms())==device_ota::RecoveryResult::RestartRequired;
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
    explicit Request(Service& value) : svc_(value),lock_(value.journal_mutex,std::defer_lock),
        target_(value.journal,value.ota_audit),checked_(target_,check_image,this) {}
    bool pending_verification() override { return svc_.guard.pending()||!svc_.guard.baseline_ready(); }
    bool acquire_hold() override { id_=svc_.acquire_upload();if(!id_)return false;lock_.lock();return true; }
    void release_hold() override { if(lock_.owns_lock())lock_.unlock();svc_.cancel(id_,true); }
    device_ota::OtaTarget& ota_target() override { return checked_; }
    uint64_t now_ms() override { return ::now_ms(); }
    void inhibit(bool) override {}
    bool start_restart() override { return svc_.prepare(id_); }
    void cancel_restart() override { svc_.cancel(id_,false); }
    void finalized() override { svc_.finalize(id_); }
    void response_finished() override { svc_.response_finished(id_); }
private:
    static bool check_image(void*) {
        meter_snapshot_t state;meter_state_snapshot(&state);
        const uint8_t format=state.record.record_version ? state.record.record_version : static_cast<uint8_t>(METER_RECORD_VERSION_LEGACY);
        return meter_image_target_compatible(format);
    }
    Service& svc_;
    std::unique_lock<std::mutex> lock_;
    device_ota::EspOtaTarget target_;
    meter::CheckedOtaTarget checked_;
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
    svc.guard_started.store(true);
    return ESP_OK;
}
extern "C" void meter_ota_ready(uint32_t flags) { service().guard.ready(flags); }
extern "C" void meter_ota_fail() { service().guard.fail(); }
extern "C" void meter_ota_poll() { service().poll(); }
bool meter_event_history_ready() { return service().event_history.ready(); }
unsigned meter_event_dropped() { return service().events.dropped_count(); }
unsigned meter_event_failed() { return service().events.failed_count(); }
bool meter_correction_recovery_failed() { return service().correction_recovery_failed.load(); }
meter_correction_decision_t meter_correction_submit(const meter_correction_request_t* request) { return service().submit_correction(request); }

std::unique_ptr<device_web::OtaPort> meter_ota_port()
{
    auto& svc=service();
    if(!svc.task||!counter_ready()||svc.checkpoint.blocked()||svc.journal_latch.failed())return {};
#if CONFIG_METER_BENCH_ENABLED
    bench_snapshot_t bench;bench_generator_snapshot(&bench);
    if(!bench.finished)return {};
#endif
    return std::unique_ptr<device_web::OtaPort>(new(std::nothrow) Request(svc));
}

bool meter_ota_confirm_baseline()
{
    auto& svc=service();
    if(!svc.guard_started.load()||(!counter_ready()&&!empty_baseline_eligible())||!svc.guard.baseline_ready())return false;
    const auto id=svc.acquire_upload();if(!id)return false;
    bool success=false;
    {
        std::lock_guard<std::mutex> lock(svc.journal_mutex);
        const auto* running=esp_ota_get_running_partition();const auto* selected=esp_ota_get_boot_partition();
        esp_ota_img_states_t state=ESP_OTA_IMG_UNDEFINED;
        const auto result=running ? esp_ota_get_state_partition(running,&state) : ESP_FAIL;
        if((counter_ready()||empty_baseline_eligible())&&svc.guard.baseline_ready()&&
           running&&(running->subtype==kPolicy.first_subtype||running->subtype==kPolicy.second_subtype)){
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
        ",\"baseline_ready\":"+(valid ? "true" : "false")+",\"can_confirm_baseline\":"+(svc.guard_started.load()&&svc.guard.baseline_ready()&&(counter_ready()||empty_baseline_eligible()) ? "true" : "false")+
        ",\"pending_verification\":"+(svc.guard.pending() ? "true" : "false")+",\"in_progress\":"+(busy ? "true" : "false")+
        ",\"audit_degraded\":"+((svc.ota_audit.degraded()||!svc.event_history.ready()||svc.audit_latch.failed()) ? "true" : "false")+
        ",\"restart_blocked\":"+(svc.checkpoint.blocked() ? "true" : "false")+",\"checkpoint\":"+svc.checkpoint.last_json()+
        ",\"audit\":"+(audit ? "{\"attempt_id\":"+device_web::json_quote(std::to_string(event.attempt_id))+
        ",\"prepared\":"+(event.prepared ? "true" : "false")+",\"failed\":"+(event.failed ? "true" : "false")+
        ",\"confirmed\":"+(event.confirmed ? "true" : "false")+",\"recovery_unconfirmed\":"+(event.recovery_unconfirmed ? "true}" : "false}") : std::string("null"))+"}";
}

device_web::OtaUploadConfig meter_ota_upload_config() { return {kSlotBytes,4096,1024,300000,10000}; }
