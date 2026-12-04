#include "meter_correction_id.hpp"
#include "mbedtls/sha256.h"
#include <array>
#include <cstring>

namespace meter {
namespace {
constexpr char kDomain[]="meter-correction-v1";
constexpr size_t kMaximumCanonicalBytes=256;
static_assert(sizeof(kDomain)-1+2*METER_ID_BYTES+1+8+8+4+1+2*(METER_EPOCH_BYTES-1)<=kMaximumCanonicalBytes);
bool name_length(const char* value,size_t* length)
{
    if(!value||!length)return false;
    size_t n=0;
    while(value[n]){
        const char c=value[n];
        if(n>=METER_ID_BYTES-1||!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||
            (c>='0'&&c<='9')||c=='-'||c=='_'))return false;
        ++n;
    }
    *length=n;return n!=0;
}
bool epoch_valid(const char value[METER_EPOCH_BYTES],bool empty)
{
    if(empty)return value[0]==0;
    for(size_t i=0;i<METER_EPOCH_BYTES-1;++i){const char c=value[i];if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;}
    return value[METER_EPOCH_BYTES-1]==0;
}
}

bool correction_operation_id(const char* device_id,const char* meter_id,const meter_correction_request_t& request,
                             char output[METER_EPOCH_BYTES])
{
    size_t device_length=0,meter_length=0;
    const bool commissioning=request.kind==METER_CORRECTION_COMMISSION;
    if(!output||!name_length(device_id,&device_length)||!name_length(meter_id,&meter_length)||
       (request.kind!=METER_CORRECTION_READING&&request.kind!=METER_CORRECTION_FACTOR&&!commissioning)||
       !request.requested_k||request.requested_k>METER_MAX_IMPULSES_PER_KWH||
       (request.kind==METER_CORRECTION_FACTOR&&request.requested_mwh)||!epoch_valid(request.expected_epoch,commissioning)||
       !epoch_valid(request.expected_boot_id,false))return false;
    std::array<uint8_t,kMaximumCanonicalBytes> bytes{};size_t used=0;
    const auto append=[&](const void* input,size_t size){std::memcpy(bytes.data()+used,input,size);used+=size;};
    const auto integer=[&](uint64_t value,unsigned size){for(unsigned i=0;i<size;++i)bytes[used++]=static_cast<uint8_t>(value>>(i*8));};
    append(kDomain,sizeof(kDomain)-1);
    integer(device_length,1);append(device_id,device_length);
    integer(meter_length,1);append(meter_id,meter_length);
    integer(request.kind,1);integer(request.expected_revision,8);integer(request.requested_mwh,8);integer(request.requested_k,4);
    integer(commissioning ? 0 : METER_EPOCH_BYTES-1,1);
    if(!commissioning)append(request.expected_epoch,METER_EPOCH_BYTES-1);
    append(request.expected_boot_id,METER_EPOCH_BYTES-1);
    std::array<uint8_t,32> digest{};
    if(mbedtls_sha256(bytes.data(),used,digest.data(),0)!=0)return false;
    constexpr char hex[]="0123456789abcdef";
    for(size_t i=0;i<16;++i){output[i*2]=hex[digest[i]>>4];output[i*2+1]=hex[digest[i]&15];}
    output[METER_EPOCH_BYTES-1]=0;
    return true;
}
}
