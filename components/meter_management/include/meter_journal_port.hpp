#pragma once

#include "device_web/journal.hpp"

namespace meter {
class JournalPort final : public device_web::JournalPort {
public:
    JournalPort(device_web::JournalPort& port,bool (*ready)()) : port_(port),ready_(ready) {}
    device_web::JournalResult read(device_web::JournalCursor after,size_t limit,device_web::JournalPage* page) override {
        return ready_() ? port_.read(after,limit,page) : device_web::JournalResult::Unavailable;
    }
private:
    device_web::JournalPort& port_;
    bool (*ready_)();
};
}
