#pragma once
#include "device_ota/journal_audit.hpp"
#include <atomic>

namespace meter {
class BestEffortOtaAudit final : public device_ota::TargetAudit, public device_ota::RecoveryAudit {
public:
    BestEffortOtaAudit(device_ota::KvAudit& legacy,device_ota::JournalAudit& history,event_journal::Store& store)
        : legacy_(legacy),history_(history),store_(store) {}
    bool prepared(const device_ota::JournalEntry& entry,uint64_t now) override {
        return write([&]{return legacy_.prepared(entry,now);},[&]{return history_.prepared(entry,now);});
    }
    bool failed(const device_ota::JournalEntry& entry,bool digest,device_ota::FailureReason reason,uint64_t now) override {
        return write([&]{return legacy_.failed(entry,digest,reason,now);},[&]{return history_.failed(entry,digest,reason,now);});
    }
    bool record_once(const device_ota::JournalEntry& entry,bool confirmed,uint64_t now) override {
        return write([&]{return legacy_.record_once(entry,confirmed,now);},[&]{return history_.record_once(entry,confirmed,now);});
    }
    bool degraded() const { return degraded_.load(); }
private:
    template<class LegacyWrite,class HistoryWrite> bool write(LegacyWrite legacy_write,HistoryWrite history_write) {
        if(store_.ready()&&!history_.failed()){
            device_ota::AuditSnapshot snapshot;
            const auto result=legacy_.snapshot(&snapshot);
            if(result==device_storage::Result::Ok){if(!history_.import_snapshot(snapshot))degraded_.store(true);}
            else if(result!=device_storage::Result::NotFound)degraded_.store(true);
        }else degraded_.store(true);
        if(!legacy_write())degraded_.store(true);
        if(!store_.ready()||history_.failed()||!history_write())degraded_.store(true);
        return true;
    }
    device_ota::KvAudit& legacy_;
    device_ota::JournalAudit& history_;
    event_journal::Store& store_;
    std::atomic<bool> degraded_{false};
};
}
