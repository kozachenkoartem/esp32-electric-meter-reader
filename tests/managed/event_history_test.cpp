#include "meter_event_history.hpp"
#include "meter_network_status.hpp"
#include "meter_journal_port.hpp"
#include "meter_image_capability.hpp"
#include "meter_checked_ota.hpp"
#include "meter_correction_event.hpp"
#include "event_journal/codec.hpp"
#include "event_journal/events.hpp"
#include "device_web/journal_store.hpp"
#include <cassert>
#include <map>

namespace {
class Kv final : public device_storage::KeyValueStore {
public:
    device_storage::Result get(const std::string& key,std::vector<uint8_t>* out) const override {
        const auto it=values.find(key);if(it==values.end())return device_storage::Result::NotFound;
        *out=it->second;return device_storage::Result::Ok;
    }
    device_storage::Result put(const std::string& key,const std::vector<uint8_t>& value) override {
        values[key]=value;return device_storage::Result::Ok;
    }
    device_storage::Result erase(const std::string& key) override {
        values.erase(key);return device_storage::Result::Ok;
    }
    std::map<std::string,std::vector<uint8_t>> values;
};
bool history_available=false;
bool available() { return history_available; }
class Port final : public device_web::JournalPort {
public:
    device_web::JournalResult read(device_web::JournalCursor,size_t,device_web::JournalPage*) override {
        ++calls;return device_web::JournalResult::Ok;
    }
    device_web::JournalResult read_before(device_web::JournalCursor before,size_t limit,device_web::JournalPage*) override {
        ++reverse_calls;last_before=before;last_limit=limit;return reverse_result;
    }
    unsigned calls=0,reverse_calls=0;
    size_t last_limit=0;
    device_web::JournalCursor last_before{};
    device_web::JournalResult reverse_result=device_web::JournalResult::Ok;
};
class Target final : public device_ota::OtaTarget {
public:
    bool begin(size_t) override { return true; }
    bool write(const void*,size_t) override { return true; }
    bool finish() override { ++finishes;return true; }
    size_t image_size() const override { return 1; }
    void reject_image() override {}
    void abort() override {}
    device_ota::OtaSelectionPreparation prepare_selection() override { ++prepares;return device_ota::OtaSelectionPreparation::Ready; }
    bool select() override { ++selections;return true; }
    unsigned finishes=0,prepares=0,selections=0;
};
class AmbiguousFlash final : public event_journal::Storage {
public:
    size_t size() const override { return flash.size(); }
    event_journal::Result read(size_t offset,void* data,size_t size) const override {
        if(fail_read){fail_read=false;return event_journal::Result::Unavailable;}
        return flash.read(offset,data,size);
    }
    event_journal::Result write(size_t offset,const void* data,size_t size) override {
        const auto result=flash.write(offset,data,size);
        if(result==event_journal::Result::Ok&&offset>=event_journal::kDataOffset&&size==event_journal::kRecordSize){
            if(fail_after_write){fail_after_write=false;return event_journal::Result::Unavailable;}
            if(fail_readback){fail_readback=false;fail_read=true;}
        }
        return result;
    }
    event_journal::Result erase(size_t offset,size_t size) override { return flash.erase(offset,size); }
    event_journal::MemoryStorage flash;
    bool fail_after_write=false,fail_readback=false;
    mutable bool fail_read=false;
};
bool compatibility(void* context) { return *static_cast<bool*>(context); }
}

int main()
{
    meter_record_t correction{};
    correction.record_version=METER_RECORD_VERSION_CORRECTION;
    correction.initial_mwh=correction.current_mwh=13123400000ULL;
    correction.impulses_per_kwh=1600;
    correction.correction.revision=1;correction.correction.boot_sequence=1;
    correction.correction.previous_mwh=12567500000ULL;correction.correction.previous_valid=true;
    correction.correction.requested_mwh=correction.initial_mwh;
    correction.correction.previous_k=correction.correction.requested_k=1600;
    correction.correction.kind=METER_CORRECTION_READING;correction.correction.pending=true;
    correction.correction.cutoff_uptime_us=123456;
    std::strcpy(correction.device_id,"meter");std::strcpy(correction.meter_id,"main");
    std::strcpy(correction.counter_epoch,"11111111111111111111111111111111");
    std::strcpy(correction.correction.previous_epoch,"22222222222222222222222222222222");
    std::strcpy(correction.correction.operation_id,"33333333333333333333333333333333");
    std::strcpy(correction.correction.origin_boot_id,"44444444444444444444444444444444");
    event_journal::Record encoded;
    assert(meter::encode_correction_event(correction,&encoded));
    meter::CorrectionEvent decoded_event{};
    assert(meter::decode_correction_event(encoded,&decoded_event));
    assert(decoded_event.revision==1&&decoded_event.previous_mwh==12567500000ULL&&decoded_event.requested_mwh==13123400000ULL);
    assert(decoded_event.previous_k==1600&&decoded_event.requested_k==1600&&decoded_event.previous_valid);
    assert(std::strcmp(decoded_event.operation_id.data(),"33333333333333333333333333333333")==0);
    auto uncertain_correction=correction;uncertain_correction.correction.install_unconfirmed=true;
    event_journal::Record uncertain_event;
    assert(meter::encode_correction_event(uncertain_correction,&uncertain_event));
    assert(meter::decode_correction_event(uncertain_event,&decoded_event)&&decoded_event.uncertain);
    assert(event_journal::decode_event(uncertain_event).event_code==meter::kUncertainCorrectionEvent);
    assert(std::string(event_journal::decode_event(encoded).name.data())=="12567.500000 -> 13123.400000 kWh");
    auto factor=correction;factor.correction.kind=METER_CORRECTION_FACTOR;
    event_journal::Record factor_event;
    assert(meter::encode_correction_event(factor,&factor_event));
    assert(std::string(event_journal::decode_event(factor_event).name.data())=="1600 -> 1600 pulses/kWh");
    auto other=encoded;other.bytes[240]^=1;assert(!meter::decode_correction_event(other,&decoded_event));
    other=encoded;other.bytes[32]^=1;assert(!meter::decode_correction_event(other,&decoded_event));
    assert(meter::same_correction_operation(encoded,other));
    other=encoded;other.bytes[96]^=1;assert(!meter::decode_correction_event(other,&decoded_event));
    auto conflicting=correction;
    conflicting.initial_mwh=conflicting.current_mwh=1;
    conflicting.correction.requested_mwh=1;
    event_journal::Record conflict_record;
    assert(meter::encode_correction_event(conflicting,&conflict_record));
    assert(meter::same_correction_operation(encoded,conflict_record));
    meter::CorrectionEvent original_event{},conflicting_event{};
    assert(meter::decode_correction_event(encoded,&original_event));
    assert(meter::decode_correction_event(conflict_record,&conflicting_event));
    assert(!meter::equal_correction_event(original_event,conflicting_event));
    event_journal::MemoryStorage event_flash;
    event_journal::Store event_store(event_flash);
    assert(event_store.initialize()==event_journal::Result::Ok);
    bool inserted=false;
    assert(event_store.append_once(&encoded,meter::same_correction_operation,&inserted)==event_journal::Result::Ok&&inserted);
    assert(event_store.append_once(&conflict_record,meter::same_correction_operation,&inserted)==event_journal::Result::Ok&&!inserted);
    event_journal::Page event_page;
    assert(event_store.read_after({},8,&event_page)==event_journal::Result::Ok&&event_page.events.size()==1);
    assert(meter::decode_correction_event(event_page.events.front(),&decoded_event)&&meter::equal_correction_event(decoded_event,original_event));
    assert(meter::persist_correction_event(event_store,correction)==meter::CorrectionAuditResult::Ok);
    assert(meter::persist_correction_event(event_store,conflicting)==meter::CorrectionAuditResult::Conflict);
    AmbiguousFlash uncertain;
    event_journal::Store uncertain_store(uncertain);
    assert(uncertain_store.initialize()==event_journal::Result::Ok);
    uncertain.fail_after_write=true;
    assert(meter::persist_correction_event(uncertain_store,correction)==meter::CorrectionAuditResult::Unavailable);
    assert(meter::persist_correction_event(uncertain_store,correction)==meter::CorrectionAuditResult::Ok);
    assert(uncertain_store.read_after({},8,&event_page)==event_journal::Result::Ok&&event_page.events.size()==1);
    AmbiguousFlash failed_readback;
    event_journal::Store failed_readback_store(failed_readback);
    assert(failed_readback_store.initialize()==event_journal::Result::Ok);
    failed_readback.fail_readback=true;
    assert(meter::persist_correction_event(failed_readback_store,correction)==meter::CorrectionAuditResult::Unavailable);
    assert(meter::persist_correction_event(failed_readback_store,correction)==meter::CorrectionAuditResult::Ok);
    meter::ImageCapability current{3,1,2,1,1,true};
    meter::ImageCapability next{4,1,2,1,2,true};
    assert(meter::compatible_upgrade(current,next,2));
    next.release=3;assert(!meter::compatible_upgrade(current,next,2));
    next.release=4;next.test_mode=false;assert(!meter::compatible_upgrade(current,next,2));
    next.test_mode=true;next.read_max=1;assert(!meter::compatible_upgrade(current,next,2));
    next.pending_write_max=1;assert(!meter::compatible_upgrade(current,next,1));
    next.pending_write_max=2;
    next.read_max=2;next.pending_write_max=3;assert(!meter::compatible_upgrade(current,next,2));
    next.pending_write_max=2;assert(!meter::compatible_upgrade(current,next,3));
    std::array<uint8_t,meter::kImageCapabilityBytes> capability{};
    assert(meter::encode_image_capability(current,&capability));
    meter::ImageCapability decoded{};
    assert(meter::decode_image_capability(capability.data(),capability.size(),&decoded));
    assert(decoded.release==current.release&&decoded.read_min==1&&decoded.read_max==2&&decoded.test_mode);
    assert(!meter::decode_image_capability(capability.data(),capability.size()-1,&decoded));
    capability[0]^=1;
    assert(!meter::decode_image_capability(capability.data(),capability.size(),&decoded));
    Target target;bool compatible=false;meter::CheckedOtaTarget checked(target,compatibility,&compatible);
    device_ota::OtaTransaction transaction(checked,1);
    const char image_byte='x';
    assert(transaction.begin(1)==device_ota::OtaTransactionResult::Ok);
    assert(transaction.write(&image_byte,1)==device_ota::OtaTransactionResult::Ok);
    assert(transaction.finish()==device_ota::OtaTransactionResult::Failed);
    assert(target.finishes==1&&target.prepares==0&&target.selections==0);
    device_network::WifiStatus network;
    network.trial=true;network.ap_closing=true;network.last_trial="failed\"test";
    const auto fields=meter::network_status_fields(network);
    assert(fields.find("\"trial\":true")!=std::string::npos);
    assert(fields.find("\"ap_closing\":true")!=std::string::npos);
    assert(fields.find("\"last_trial\":\"failed\\\"test\"")!=std::string::npos);
    assert(fields.find("\"maintenance\":false")!=std::string::npos);
    Port port;meter::JournalPort gated(port,available);device_web::JournalPage output;
    assert(gated.read({},1,&output)==device_web::JournalResult::Unavailable&&port.calls==0);
    assert(gated.read_before({},1,&output)==device_web::JournalResult::Unavailable&&port.reverse_calls==0);
    history_available=true;
    assert(gated.read({},1,&output)==device_web::JournalResult::Ok&&port.calls==1);
    assert(gated.read_before({4,9},5,&output)==device_web::JournalResult::Ok&&port.reverse_calls==1);
    assert(port.last_before.epoch==4&&port.last_before.sequence==9&&port.last_limit==5);
    port.reverse_result=device_web::JournalResult::InvalidCursor;
    assert(gated.read_before({},1,&output)==device_web::JournalResult::InvalidCursor);
    device_web::JournalStorePort store_port(event_store);
    meter::JournalPort live_port(store_port,available);
    const auto reverse_page=device_web::journal_response("/api/device/events?before=0:0",&live_port,{});
    assert(reverse_page.status==200&&reverse_page.body.find("\"next_before\":\"1:1\"")!=std::string::npos);
    Kv kv;
    device_ota::AuditFaultLatch latch;
    device_ota::KvAudit legacy(kv,latch,"ota_audit");
    device_ota::JournalEntry attempt;
    attempt.attempt_id=42;attempt.image_size=1024;
    assert(legacy.prepared(attempt,1)&&legacy.record_once(attempt,true,2));
    event_journal::MemoryStorage flash;
    event_journal::Store store(flash);
    device_ota::JournalAudit journal(store);
    device_ota::MirroredJournalAudit mirror(legacy,journal);
    meter::EventHistory history(store,mirror);
    assert(history.prepare_store());
    assert(store.ready()&&!history.ready());
    event_journal::Page page;
    assert(store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.empty());
    assert(history.initialize());
    assert(history.ready());
    assert(history.initialize());
    assert(store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==2);
    device_ota::AuditSnapshot snapshot;
    assert(legacy.snapshot(&snapshot)==device_storage::Result::Ok&&snapshot.confirmed);

    event_journal::MemoryStorage interrupted;
    event_journal::Store interrupted_store(interrupted);
    assert(interrupted_store.initialize()==event_journal::Result::Ok);
    interrupted.fail_next_append();
    device_ota::JournalAudit interrupted_journal(interrupted_store);
    device_ota::MirroredJournalAudit interrupted_mirror(legacy,interrupted_journal);
    meter::EventHistory interrupted_history(interrupted_store,interrupted_mirror);
    assert(!interrupted_history.initialize()&&!interrupted_history.ready());
    assert(legacy.snapshot(&snapshot)==device_storage::Result::Ok&&snapshot.confirmed);
    event_journal::Store recovered_store(interrupted);
    device_ota::JournalAudit recovered_journal(recovered_store);
    device_ota::MirroredJournalAudit recovered_mirror(legacy,recovered_journal);
    meter::EventHistory recovered(recovered_store,recovered_mirror);
    assert(recovered.initialize()&&recovered.initialize());
    assert(recovered_store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==2);

    event_journal::MemoryStorage unknown;
    unknown.corrupt_byte(event_journal::kDataOffset);
    event_journal::Store unknown_store(unknown);
    device_ota::JournalAudit unknown_journal(unknown_store);
    device_ota::MirroredJournalAudit unknown_mirror(legacy,unknown_journal);
    meter::EventHistory rejected(unknown_store,unknown_mirror);
    assert(!rejected.initialize()&&!rejected.ready());
    uint8_t byte=0xff;
    assert(unknown.read(event_journal::kDataOffset,&byte,1)==event_journal::Result::Ok&&byte!=0xff);
}
