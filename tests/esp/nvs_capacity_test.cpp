#include "device_storage/nvs.hpp"
#include "meter_persistence.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <array>
#include <vector>

namespace {
constexpr char kPartition[] = "nvs_probe";
constexpr auto kAddress = 0x12000;
constexpr auto kBytes = 0x6000;
constexpr auto kCounterBytes = 256;
constexpr auto kRounds = 80;
using Result = device_storage::Result;

bool replace_counter(device_storage::NvsStore& counter, unsigned generation)
{
    const std::vector<uint8_t> expected(kCounterBytes,static_cast<uint8_t>(generation));
    std::vector<uint8_t> actual;
    return counter.put("snapshot",expected) == Result::Ok &&
        counter.get("snapshot",&actual) == Result::Ok && actual == expected;
}

bool test()
{
    const auto* partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_NVS,kPartition);
    if (!partition || partition->address != kAddress || partition->size != kBytes) return false;
    // Удаление разрешено исключительно для специально размеченного scratch-раздела.
    if (nvs_flash_erase_partition(kPartition) != ESP_OK || nvs_flash_init_partition(kPartition) != ESP_OK) return false;
    device_storage::NvsStore prod("meter_prod",kPartition), test("meter_test",kPartition);
    device_storage::NvsStore prod_cfg("meter_cfg_prod",kPartition), test_cfg("meter_cfg_test",kPartition);
    device_storage::NvsStore unrelated("preexisting",kPartition);
    const std::vector<uint8_t> sentinel(512,0xa5);
    if (unrelated.put("retained",sentinel) != Result::Ok ||
        !replace_counter(prod,0) || !replace_counter(test,0)) return false;
    const std::array<size_t,8> sizes{1024,52,128,258,64,48,512,4099};
    unsigned admitted = 0, rejected = 0;
    for (unsigned round = 1; round <= kRounds; ++round) {
        for (auto* store : {&prod_cfg,&test_cfg}) {
            for (size_t i = 0; i < sizes.size(); ++i) {
                nvs_stats_t stats{};
                if (nvs_get_stats(kPartition,&stats) != ESP_OK) return false;
                if (!meter_persistence_admit(kBytes,stats.free_entries,sizes[i])) { ++rejected; continue; }
                const std::string key = "record_" + std::to_string(i);
                if (store->put(key,std::vector<uint8_t>(sizes[i],static_cast<uint8_t>(round))) != Result::Ok) return false;
                ++admitted;
                // После каждой разрешённой записи настроек обе записи счётчиков должны обновляться.
                if (!replace_counter(prod,round) || !replace_counter(test,round)) return false;
            }
        }
        if (!replace_counter(prod,round) || !replace_counter(test,round)) return false;
    }
    std::vector<uint8_t> retained;
    if (unrelated.get("retained",&retained) != Result::Ok || retained != sentinel) return false;
    ESP_LOGI("capacity", "admitted=%u rejected=%u rounds=%u",admitted,rejected,kRounds);
    return admitted && rejected;
}
}

extern "C" void app_main()
{
    const bool passed = test();
    ESP_LOGI("capacity", "NVS_CAPACITY_%s",passed ? "PASS" : "FAIL");
}
