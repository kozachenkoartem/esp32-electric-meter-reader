#pragma once
#include "device_storage/kv.hpp"
#include "meter_persistence.h"

namespace meter {
class ConfigStore final : public device_storage::KeyValueStore {
public:
    explicit ConfigStore(device_storage::KeyValueStore& underlying) : underlying_(underlying) {}
    device_storage::Result get(const std::string& key, std::vector<uint8_t>* value) const override {
        Guard guard;
        return guard.ready ? underlying_.get(key, value) : device_storage::Result::Failed;
    }
    device_storage::Result put(const std::string& key, const std::vector<uint8_t>& value) override {
        Guard guard;
        if (!guard.ready || meter_persistence_admit_write(value.size()) != ESP_OK) return device_storage::Result::Failed;
        return underlying_.put(key, value);
    }
    device_storage::Result erase(const std::string& key) override {
        Guard guard;
        if (!guard.ready) return device_storage::Result::Failed;
        std::vector<uint8_t> existing;
        const auto result=underlying_.get(key,&existing);
        if(result!=device_storage::Result::Ok)return result;
        // Namespace уже существует: удаление не создаёт записи и освобождает место для GC.
        return underlying_.erase(key);
    }
private:
    struct Guard {
        bool ready = meter_persistence_lock() == ESP_OK;
        ~Guard() { if (ready) meter_persistence_unlock(); }
    };
    device_storage::KeyValueStore& underlying_;
};
}
device_storage::KeyValueStore& meter_config_store();
