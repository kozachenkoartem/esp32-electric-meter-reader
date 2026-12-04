#include "meter_ota_audit.hpp"
#include "device_ota/kv_audit.hpp"
#include "event_journal/codec.hpp"
#include "event_journal/events.hpp"
#include <cassert>
#include <map>

namespace {
class Storage final : public device_storage::KeyValueStore {
public:
    device_storage::Result get(const std::string& key,std::vector<uint8_t>* out) const override {
        if(fail_read)return device_storage::Result::Failed;
        const auto it=values.find(key);if(it==values.end())return device_storage::Result::NotFound;
        *out=it->second;return device_storage::Result::Ok;
    }
    device_storage::Result put(const std::string& key,const std::vector<uint8_t>& value) override {
        if(fail_write)return device_storage::Result::Failed;
        values[key]=value;return device_storage::Result::Ok;
    }
    device_storage::Result erase(const std::string& key) override { values.erase(key);return device_storage::Result::Ok; }
    mutable bool fail_read=false;
    bool fail_write=false;
    std::map<std::string,std::vector<uint8_t>> values;
};
device_ota::JournalEntry attempt() {
    device_ota::JournalEntry entry;entry.attempt_id=42;entry.image_size=1024;entry.sha256.fill(7);return entry;
}
}

int main()
{
    {
        Storage kv;device_ota::AuditFaultLatch latch;device_ota::KvAudit legacy(kv,latch,"audit");
        event_journal::MemoryStorage flash;event_journal::Store store(flash);assert(store.initialize()==event_journal::Result::Ok);
        device_ota::JournalAudit history(store);meter::BestEffortOtaAudit audit(legacy,history,store);
        const auto entry=attempt();assert(audit.prepared(entry,1));assert(audit.record_once(entry,true,2));
        assert(!audit.degraded());device_ota::AuditSnapshot snapshot;
        assert(legacy.snapshot(&snapshot)==device_storage::Result::Ok&&snapshot.prepared&&snapshot.confirmed);
        event_journal::Page page;assert(store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==2);
    }
    {
        Storage kv;device_ota::AuditFaultLatch latch;device_ota::KvAudit legacy(kv,latch,"audit");
        event_journal::MemoryStorage flash;event_journal::Store store(flash);
        device_ota::JournalAudit history(store);meter::BestEffortOtaAudit audit(legacy,history,store);
        const auto entry=attempt();assert(audit.prepared(entry,1));assert(audit.record_once(entry,true,2));
        assert(audit.degraded());device_ota::AuditSnapshot snapshot;
        assert(legacy.snapshot(&snapshot)==device_storage::Result::Ok&&snapshot.prepared&&snapshot.confirmed);
    }
    {
        Storage kv;kv.fail_read=true;device_ota::AuditFaultLatch latch;device_ota::KvAudit legacy(kv,latch,"audit");
        event_journal::MemoryStorage flash;event_journal::Store store(flash);assert(store.initialize()==event_journal::Result::Ok);
        device_ota::JournalAudit history(store);meter::BestEffortOtaAudit audit(legacy,history,store);
        const auto entry=attempt();assert(audit.prepared(entry,1));assert(audit.record_once(entry,true,2));
        assert(audit.degraded());event_journal::Page page;
        assert(store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==2);
    }
    {
        Storage kv;kv.fail_write=true;device_ota::AuditFaultLatch latch;device_ota::KvAudit legacy(kv,latch,"audit");
        event_journal::MemoryStorage flash;event_journal::Store store(flash);assert(store.initialize()==event_journal::Result::Ok);
        device_ota::JournalAudit history(store);meter::BestEffortOtaAudit audit(legacy,history,store);
        const auto entry=attempt();assert(audit.prepared(entry,1));assert(audit.record_once(entry,true,2));
        assert(audit.degraded());event_journal::Page page;
        assert(store.read_after({},8,&page)==event_journal::Result::Ok&&page.events.size()==2);
    }
    {
        Storage kv;device_ota::AuditFaultLatch latch;device_ota::KvAudit legacy(kv,latch,"audit");
        event_journal::MemoryStorage flash;event_journal::Store store(flash);assert(store.initialize()==event_journal::Result::Ok);
        device_ota::JournalAudit history(store);meter::BestEffortOtaAudit audit(legacy,history,store);
        flash.fail_next_append();const auto entry=attempt();assert(audit.prepared(entry,1));assert(audit.record_once(entry,true,2));
        assert(audit.degraded());device_ota::AuditSnapshot snapshot;
        assert(legacy.snapshot(&snapshot)==device_storage::Result::Ok&&snapshot.prepared&&snapshot.confirmed);
    }
    {
        Storage kv;kv.fail_read=true;device_ota::AuditFaultLatch latch;device_ota::KvAudit legacy(kv,latch,"audit");
        event_journal::MemoryStorage flash;event_journal::Store store(flash);
        device_ota::JournalAudit history(store);meter::BestEffortOtaAudit audit(legacy,history,store);
        const auto entry=attempt();assert(audit.prepared(entry,1));assert(audit.failed(entry,false,device_ota::FailureReason::WriteFailed,2));
        assert(audit.degraded());
    }
}
