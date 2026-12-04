#include "meter_image_capability.hpp"
#include "sdkconfig.h"

// Описание находится в проверяемом образе и используется до выбора OTA-слота.
extern "C" __attribute__((section(".rodata_custom_desc"),used))
const uint8_t meter_image_capabilities[meter::kImageCapabilityBytes] = {
    'E','M','R','C','A','P','0','1',
    METER_RECORD_VERSION_LEGACY,METER_RECORD_VERSION_CORRECTION,
    METER_RECORD_VERSION_LEGACY,METER_RECORD_VERSION_CORRECTION,
#if CONFIG_METER_TEST_MODE
    1,
#else
    0,
#endif
    0,
    static_cast<uint8_t>(CONFIG_METER_FIRMWARE_RELEASE),
    static_cast<uint8_t>(CONFIG_METER_FIRMWARE_RELEASE >> 8),
    static_cast<uint8_t>(CONFIG_METER_FIRMWARE_RELEASE >> 16),
    static_cast<uint8_t>(CONFIG_METER_FIRMWARE_RELEASE >> 24),
    0,0,0,0,0,0
};
