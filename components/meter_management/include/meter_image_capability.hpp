#pragma once

#include <cstdint>
#include <array>
#include <cstddef>
#include <cstring>
#include "meter_math.h"

namespace meter {
struct ImageCapability {
    uint32_t release;
    uint8_t read_min,read_max,pending_write_min,pending_write_max;
    bool test_mode;
};
inline constexpr size_t kImageCapabilityBytes=24;
inline constexpr std::array<uint8_t,8> kImageCapabilityMagic={'E','M','R','C','A','P','0','1'};

inline bool valid_capability(const ImageCapability& value)
{
    return value.release && value.read_min && value.read_min<=value.read_max &&
        value.pending_write_min>=value.read_min && value.pending_write_min<=value.pending_write_max &&
        value.pending_write_max<=value.read_max;
}

inline bool compatible_upgrade(const ImageCapability& current,const ImageCapability& next,uint8_t format)
{
    return valid_capability(current)&&valid_capability(next)&&next.release>current.release&&
        next.test_mode==current.test_mode&&format>=current.read_min&&format<=current.read_max&&
        format>=next.read_min&&format<=next.read_max&&
        METER_RECORD_VERSION_CORRECTION>=next.read_min&&METER_RECORD_VERSION_CORRECTION<=next.read_max&&
        format>=next.pending_write_min&&format<=next.pending_write_max&&
        next.pending_write_min>=current.read_min&&next.pending_write_max<=current.read_max;
}

inline bool encode_image_capability(const ImageCapability& value,std::array<uint8_t,kImageCapabilityBytes>* out)
{
    if(!out||!valid_capability(value))return false;
    out->fill(0);
    std::memcpy(out->data(),kImageCapabilityMagic.data(),kImageCapabilityMagic.size());
    (*out)[8]=value.read_min;(*out)[9]=value.read_max;(*out)[10]=value.pending_write_min;
    (*out)[11]=value.pending_write_max;(*out)[12]=value.test_mode ? 1 : 0;
    for(unsigned i=0;i<4;++i)(*out)[14+i]=static_cast<uint8_t>(value.release>>(i*8));
    return true;
}

inline bool decode_image_capability(const uint8_t* bytes,size_t size,ImageCapability* out)
{
    if(!bytes||!out||size!=kImageCapabilityBytes||
        std::memcmp(bytes,kImageCapabilityMagic.data(),kImageCapabilityMagic.size())||bytes[12]>1||bytes[13])return false;
    for(size_t i=18;i<size;++i)if(bytes[i])return false;
    uint32_t release=0;
    for(unsigned i=0;i<4;++i)release|=static_cast<uint32_t>(bytes[14+i])<<(i*8);
    const ImageCapability value{release,bytes[8],bytes[9],bytes[10],bytes[11],bytes[12]!=0};
    if(!valid_capability(value))return false;
    *out=value;
    return true;
}
}
