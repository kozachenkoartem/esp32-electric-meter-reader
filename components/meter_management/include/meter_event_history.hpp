#pragma once

#include "device_ota/journal_audit.hpp"
#include <atomic>

event_journal::Store& meter_event_store();
bool meter_event_history_ready();
unsigned meter_event_dropped();
unsigned meter_event_failed();
bool meter_correction_recovery_failed();

namespace meter {
class EventHistory {
public:
    EventHistory(event_journal::Store& store,device_ota::MirroredJournalAudit& audit)
        : store_(store),audit_(audit) {}
    bool prepare_store() {
        State expected=State::Uninitialized;
        if(!state_.compare_exchange_strong(expected,State::Preparing))
            return expected==State::StoreReady||expected==State::Importing||expected==State::Ready;
        const bool ok=store_.initialize()==event_journal::Result::Ok;
        state_.store(ok ? State::StoreReady : State::Failed);
        return ok;
    }
    bool initialize() {
        if(!prepare_store())return false;
        State expected=State::StoreReady;
        if(!state_.compare_exchange_strong(expected,State::Importing))return ready();
        const bool ok=audit_.import_latest();
        state_.store(ok ? State::Ready : State::Failed);
        return ok;
    }
    bool ready() const { return state_.load()==State::Ready&&audit_.healthy(); }
private:
    enum class State { Uninitialized,Preparing,StoreReady,Importing,Ready,Failed };
    event_journal::Store& store_;
    device_ota::MirroredJournalAudit& audit_;
    std::atomic<State> state_{State::Uninitialized};
};
}
