#include "meter_image_capability.hpp"
#include "meter_image_esp.hpp"
#include "esp_ota_ops.h"
#include <array>
#include <cassert>
#include <cstring>

extern "C" const uint8_t meter_image_capabilities[meter::kImageCapabilityBytes] = {
    'E','M','R','C','A','P','0','1',1,2,1,2,1,0,3,0,0,0,0,0,0,0,0,0
};
namespace {
esp_partition_t target{ESP_PARTITION_TYPE_APP,0x11,0x230000,0x1d0000,"ota_1"};
std::array<uint8_t,meter::kImageCapabilityBytes> image;
bool fail_read=false,missing_target=false;
}
extern "C" const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t*) { return missing_target ? nullptr : &target; }
extern "C" esp_err_t esp_partition_read(const esp_partition_t* partition,size_t offset,void* out,size_t size) {
    assert(partition==&target&&offset==288&&size==image.size());
    if(fail_read)return ESP_FAIL;
    std::memcpy(out,image.data(),size);return ESP_OK;
}
int main()
{
    meter::ImageCapability next{4,1,2,1,2,true};
    assert(meter::encode_image_capability(next,&image));
    assert(meter_image_target_compatible(METER_RECORD_VERSION_LEGACY));
    assert(meter_image_target_compatible(METER_RECORD_VERSION_CORRECTION));
    next.release=3;assert(meter::encode_image_capability(next,&image));
    assert(!meter_image_target_compatible(METER_RECORD_VERSION_CORRECTION));
    next.release=4;next.test_mode=false;assert(meter::encode_image_capability(next,&image));
    assert(!meter_image_target_compatible(METER_RECORD_VERSION_CORRECTION));
    next.test_mode=true;assert(meter::encode_image_capability(next,&image));
    image[0]^=1;assert(!meter_image_target_compatible(METER_RECORD_VERSION_CORRECTION));image[0]^=1;
    fail_read=true;assert(!meter_image_target_compatible(METER_RECORD_VERSION_CORRECTION));fail_read=false;
    missing_target=true;assert(!meter_image_target_compatible(METER_RECORD_VERSION_CORRECTION));
}
