#pragma once
#include "device_storage/kv.hpp"
#include "meter_storage.h"
#include <atomic>
#include <string>

namespace meter {
class RestartCheckpoint {
public:
    explicit RestartCheckpoint(device_storage::KeyValueStore& storage) : storage_(storage) {}
    RestartCheckpoint(const RestartCheckpoint&) = delete;
    RestartCheckpoint& operator=(const RestartCheckpoint&) = delete;
    bool prepare(const char* reason);
    bool prepare_rollback();
    void cancel();
    bool ready() const { return ready_; }
    bool blocked() const { return metadata_fault_.load(); }
    std::string last_json();
private:
    bool capture_and_save(uint32_t timeout_ms);
    device_storage::KeyValueStore& storage_;
    uint32_t receiver_ticket_ = 0, writer_ticket_ = 0;
    meter_record_t record_{};
    int64_t cutoff_us_ = 0;
    bool ready_ = false;
    std::atomic<bool> metadata_fault_{false};
};
}
