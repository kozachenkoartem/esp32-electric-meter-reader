#pragma once
#include "device_network/owner.hpp"
#include "device_storage/kv.hpp"
#include <string>
#include <optional>

enum class MeterTimeResult { Ok, Invalid, Busy, Failed };
struct MeterTimeStatus {
    std::string server;
    bool available = false;
    bool synchronized = false;
    bool settings_error = false;
    uint64_t attempt_age_ms = 0;
    std::optional<int64_t> utc_ms;
    std::optional<uint64_t> last_sync_age_ms;
};
MeterTimeStatus meter_time_status();
MeterTimeResult meter_time_set_server(const std::string& server);

device_network::NetworkOwner& meter_network_owner();
device_storage::KeyValueStore& meter_config_store();
