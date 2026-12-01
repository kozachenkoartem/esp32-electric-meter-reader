#include "meter_checkpoint.hpp"
#include "pulse_counter.h"
#include "meter_status.h"
extern "C" {
#include "meter_state.h"
}
#include "cJSON.h"
#include <cassert>
#include <cstring>
#include <cstdlib>

namespace {
bool paused,sealed,fail_counter,fail_metadata;
unsigned pauses;
unsigned allocations;
void* fail_second_allocation(size_t size) { return ++allocations==2 ? nullptr : std::malloc(size); }
class Store final : public device_storage::KeyValueStore {
public:
    std::vector<uint8_t> bytes;
    device_storage::Result get(const std::string& key,std::vector<uint8_t>* out) const override {
        assert(key=="restart_ckpt");
        if(bytes.empty())return device_storage::Result::NotFound;
        *out=bytes;return device_storage::Result::Ok;
    }
    device_storage::Result put(const std::string& key,const std::vector<uint8_t>& value) override {
        assert(paused&&sealed&&key=="restart_ckpt");bytes=value;
        return fail_metadata ? device_storage::Result::Failed : device_storage::Result::Ok;
    }
    device_storage::Result erase(const std::string&) override { assert(false);return device_storage::Result::Failed; }
};
}
extern "C" void meter_state_snapshot(meter_snapshot_t* out) { *out={};out->write_allowed=true;strcpy(out->storage_state,"READY"); }
extern "C" esp_err_t pulse_counter_pause_for_restart(uint32_t,uint32_t* ticket) { ++pauses;assert(!paused);paused=true;*ticket=41;return ESP_OK; }
extern "C" void pulse_counter_resume_after_failed_restart(uint32_t ticket) { assert(ticket==41&&paused);paused=false; }
extern "C" void pulse_counter_snapshot(pulse_counter_snapshot_t* out) { *out={};out->restart_cutoff_us=123000; }
extern "C" esp_err_t meter_storage_checkpoint_for_restart(uint32_t,meter_record_t* out,uint32_t* ticket) {
    assert(paused);*ticket=0;
    if(fail_counter)return ESP_ERR_TIMEOUT;
    sealed=true;*ticket=51;*out={};out->pulse_total=1234;out->generation=8;
    strcpy(out->device_id,"meter-main");strcpy(out->meter_id,"main");
    out->impulses_per_kwh=1600;out->current_mwh=771250;
    strcpy(out->counter_epoch,"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");return ESP_OK;
}
extern "C" void meter_storage_cancel_restart(uint32_t ticket) { assert(ticket==51&&sealed);sealed=false; }
extern "C" const char* meter_boot_id() { return "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"; }

int main()
{
    Store store;meter::RestartCheckpoint checkpoint(store);
    assert(checkpoint.prepare("ota")&&checkpoint.ready()&&paused&&sealed);
    auto* json=cJSON_ParseWithLength(reinterpret_cast<const char*>(store.bytes.data()),store.bytes.size());assert(json);
    assert(strcmp(cJSON_GetObjectItemCaseSensitive(json,"pulse_total")->valuestring,"1234")==0);
    assert(strcmp(cJSON_GetObjectItemCaseSensitive(json,"generation")->valuestring,"8")==0);
    assert(strcmp(cJSON_GetObjectItemCaseSensitive(json,"cutoff_uptime_us")->valuestring,"123000")==0);
    cJSON_Delete(json);
    checkpoint.cancel();assert(!checkpoint.ready()&&!paused&&!sealed);
    const auto previous=store.bytes;
    cJSON_Hooks hooks{fail_second_allocation,std::free};allocations=0;cJSON_InitHooks(&hooks);
    const bool incomplete=checkpoint.prepare("forward");
    cJSON_InitHooks(nullptr);
    if(incomplete)checkpoint.cancel();
    assert(!incomplete&&store.bytes==previous&&!paused&&!sealed&&!checkpoint.blocked());
    fail_counter=true;
    assert(!checkpoint.prepare("ota")&&!paused&&!sealed&&!checkpoint.blocked());
    fail_counter=false;fail_metadata=true;
    assert(!checkpoint.prepare("ota")&&!paused&&!sealed&&checkpoint.blocked());
    unsigned before=pauses;
    assert(!checkpoint.prepare("ota")&&pauses==before);
    // Восстановление неисправного образа не должно зависеть от записи метаданных.
    assert(checkpoint.prepare_rollback()&&paused&&sealed);
    checkpoint.cancel();assert(!paused&&!sealed);
}
