#include "meter_image_esp.hpp"
#include "meter_image_capability.hpp"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"

extern "C" const uint8_t meter_image_capabilities[meter::kImageCapabilityBytes];

bool meter_image_target_compatible(uint8_t current_format)
{
    constexpr size_t offset=sizeof(esp_image_header_t)+sizeof(esp_image_segment_header_t)+sizeof(esp_app_desc_t);
    const auto* target=esp_ota_get_next_update_partition(nullptr);
    if(!target||target->size<offset+meter::kImageCapabilityBytes)return false;
    std::array<uint8_t,meter::kImageCapabilityBytes> encoded{};
    meter::ImageCapability current{},next{};
    return meter::decode_image_capability(meter_image_capabilities,meter::kImageCapabilityBytes,&current)&&
        esp_partition_read(target,offset,encoded.data(),encoded.size())==ESP_OK&&
        meter::decode_image_capability(encoded.data(),encoded.size(),&next)&&
        meter::compatible_upgrade(current,next,current_format);
}
