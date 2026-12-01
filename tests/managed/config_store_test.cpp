#include <cassert>
#include <map>
#include "meter_config_store.hpp"
#include "meter_network_bootstrap.hpp"
#include "device_network/persistent_settings.hpp"

namespace {
bool locked, fail_lock;
size_t free_entries = 756;
class MemoryStore final : public device_storage::KeyValueStore {
public:
    device_storage::Result get(const std::string& key, std::vector<uint8_t>* out) const override {
        assert(locked);
        const auto found = values.find(key);
        if (found == values.end()) return device_storage::Result::NotFound;
        *out = found->second;
        return device_storage::Result::Ok;
    }
    device_storage::Result put(const std::string& key, const std::vector<uint8_t>& value) override {
        assert(locked);
        values[key] = value;
        return device_storage::Result::Ok;
    }
    device_storage::Result erase(const std::string& key) override {
        assert(locked);
        return values.erase(key) ? device_storage::Result::Ok : device_storage::Result::NotFound;
    }
    std::map<std::string,std::vector<uint8_t>> values;
};
}
extern "C" esp_err_t meter_persistence_lock() { assert(!locked); if (fail_lock) return ESP_ERR_INVALID_STATE; locked = true; return ESP_OK; }
extern "C" void meter_persistence_unlock() { assert(locked); locked = false; }
extern "C" esp_err_t meter_persistence_admit_write(size_t bytes) { assert(locked); return meter_persistence_admit(0x6000,free_entries,bytes) ? ESP_OK : ESP_ERR_NO_MEM; }

int main()
{
    MemoryStore underlying;
    meter::ConfigStore store(underlying);
    using Result = device_storage::Result;
    const std::vector<uint8_t> original{1,2,3};
    assert(store.put("wifi",original) == Result::Ok);
    free_entries = 252;
    assert(store.put("wifi",{4,5,6}) == Result::Failed);
    std::vector<uint8_t> value;
    assert(store.get("wifi",&value) == Result::Ok && value == original);
    // Удаление существующего ключа освобождает место и не должно блокироваться резервом.
    assert(store.erase("wifi") == Result::Ok);
    assert(store.get("wifi",&value) == Result::NotFound);
    free_entries = 756;
    assert(store.put("wifi",original)==Result::Ok);
    assert(store.put("tls",std::vector<uint8_t>(4100,0)) == Result::Failed);
    assert(store.get("tls",&value) == Result::NotFound);
    assert(store.erase("wifi") == Result::Ok);
    assert(store.get("wifi",&value) == Result::NotFound);
    fail_lock = true;
    assert(store.put("wifi",original) == Result::Failed);
    assert(store.get("wifi",&value) == Result::Failed);
    assert(!locked && underlying.values.empty());
    fail_lock=false;
    MemoryStore raw_settings;meter::ConfigStore persistent(raw_settings);
    device_network::StorageFaultLatch latch;
    device_network::PersistentSettings first(persistent,latch,{"wifi","wifi_guard","ap_pass","example-ap-pass"});
    bool configured=true;
    assert(meter::bootstrap_network_settings(first,&configured)==device_network::SettingsResult::Ok&&!configured);
    // Следующий образ без встроенного AP-пароля должен использовать сохранённое значение.
    device_network::PersistentSettings after_ota(persistent,latch,{"wifi","wifi_guard","ap_pass",""});
    assert(meter::bootstrap_network_settings(after_ota,&configured)==device_network::SettingsResult::Ok);
    std::string password;bool custom=false;
    assert(after_ota.load_ap_password(&password,&custom)==device_network::SettingsResult::Ok&&custom&&password=="example-ap-pass");
    MemoryStore corrupt;meter::ConfigStore corrupt_store(corrupt);corrupt.values["wifi"]={0xff};
    device_network::StorageFaultLatch corrupt_latch;
    device_network::PersistentSettings broken(corrupt_store,corrupt_latch,{"wifi","wifi_guard","ap_pass","example-ap-pass"});
    assert(meter::bootstrap_network_settings(broken,&configured)==device_network::SettingsResult::Corrupt);
    assert(corrupt_store.get("ap_pass",&value)==Result::NotFound);
}
